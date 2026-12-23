/// @file        NetHttpServer.cpp
/// @brief       HTTP 服务端实现（基于 Boost.Beast，只做报文收发，不含路由）
/// @details     解析请求 → 交给业务回调 → 业务通过会话接口回包。
///              方法、目标（含 query）、请求体全部原样交给业务层，本层不做任何分发。
/// @author      jyoushitou
/// @date        2026-09-16
/// @copyright   Copyright (c) 2026

// 头文件
#include "NetHttpServer.h"

#include <chrono>
#include <exception>
#include <memory>
#include <string>

#include "Utils.h"

#include "HttpSession.h"
#include "HttpUtil.h"

namespace Net::Server::HttpServer
{
    /// @brief      构造函数
    /// @details    接管 socket，并把空闲超时与发送上限交给基类；随后记一次活动时间
    /// @param[in] io 存储 io_context
    /// @param[in] sock 已 accept 的连接 socket（内部 move 给基类）
    /// @param[in] HF TCP 侧回调（本模块不使用，仅为与 Session 的构造签名保持对称）
    /// @param[in] timeout 空闲超时时间（秒，传 0 时基类回退为 60）
    /// @param[in] maxSendBufLen 发送队列积压上限（HTTP 不使用基类发送队列）
    /// @param[in] maxHttpSendBufLen 请求头 / 请求体的长度上限
    /// @warning    构造完成后必须马上交给 shared_ptr 持有，否则 start() 里的
    ///             shared_from_this() 会抛 std::bad_weak_ptr
    /// @note       基类拿到的是空回调：HTTP 会话绝不能走基类「读 12 字节二进制头」的链路
    HttpSession::HttpSession(boost::asio::io_context& io, boost::asio::ip::tcp::socket sock,
                             std::shared_ptr<HttpHandleFunction> HF, long long timeout, int maxSendBufLen,
                             int maxHttpHeaderLen, int maxHttpSendBufLen, bool trustProxy)
        : Net::Server::Session(io, std::move(sock), nullptr, timeout, maxSendBufLen)
    {
        // 是否信任代理头判定客户端 IP：由 HttpServer::setTrustProxy() 在创建会话时快照一次
        this->trustProxy = trustProxy;
        // 请求头 / 请求体上限：非正数回退为默认 10MB
        if (maxHttpSendBufLen <= 0)
        {
            Utils::Out::Release::outWarn("maxHttpSendBufLen 非法，已回退为默认1024*1024*10");
        }
        this->maxHttpSendBufLen = (maxHttpSendBufLen > 0) ? maxHttpSendBufLen : 1024 * 1024 * 10;

        // 请求头上限（非正数回退为 8KB）：原来这里漏了赋值，header_limit 一直用成员默认值
        this->maxHttpHeadLen = (maxHttpHeaderLen > 0) ? maxHttpHeaderLen : 1024 * 8;

        // 业务回调：原来漏了这一行，导致 HHF 恒为 nullptr，所有请求都回 500 "handler not set"
        this->HHF = HF;

        // 创建时立即记录活动时间，防止刚建好就被巡检误判为空闲
        updateTime();
    }

    /// @brief      开始（或继续）读取下一条 HTTP 请求
    /// @details    重建解析器 → 清空请求上下文 → 异步读请求头；
    ///             读完头后按 parser 的状态决定是直接进业务还是继续读 body
    /// @note       重写基类虚函数，不走基类「读 12 字节二进制头」的链路
    void HttpSession::start()
    {
        // 已经进入关闭流程：不再挂新的读，等巡检线程按 isClosed() 回收
        if (isClosed())
        {
            return;
        }

        // HTTP/1.1 默认 Keep-Alive：每条请求处理完后可能要复用本连接继续读下一条，
        // 这里把解析器重置为初始状态（重新 make_unique，任何 Boost 版本都兼容）
        parser = std::make_unique<boost::beast::http::request_parser<boost::beast::http::string_body>>();
        parser->body_limit(maxHttpSendBufLen); // 请求体上限，超了会得到 body_limit 错误
        parser->header_limit(maxHttpHeadLen);  // 请求头上限，超了会得到 header_limit 错误

        // 清空上一条请求的上下文
        // buffer 不能清：里面可能已经缓存了下一条请求的字节（HTTP pipelining）
        url = Url{};

        // 请求号：++ 返回自增后的值（1、2、3…），必须与 httpAsyncReplay 里的比较口径一致
        // （原来是 fetch_add(1) 返回旧值 → 每条异步回包都被判成"序号不匹配"）
        url.seq = ++reqSeq;

        // 新请求开始：复位忙标记、「已回包」标记与「回完就关」标记
        busy.store(false, std::memory_order_relaxed);
        busySince.store(0);
        replied.store(false, std::memory_order_relaxed);
        drainAfterReply = false; // 上一个请求若被 413/431 提前拒绝，这里清掉，别影响下一条
        closeAfterReply.store(false, std::memory_order_relaxed);

        // 更新时间
        updateTime();

        // 保活：异步回调执行期间会话不能被析构
        auto self = getSession();

        // 两段式读取的第一段：只读到请求头结束，此时 body 还没有读
        boost::beast::http::async_read_header(
            socket, buffer, *parser,
            [self](boost::system::error_code ec, std::size_t)
            {
                // 期间已经进入关闭流程（空闲超时 / 服务器
                // stop）：结果不再有意义
                if (self->isClosed())
                {
                    return;
                }

                // 对端在 keep-alive 空闲期正常关闭，不是错误
                if (ec == boost::beast::http::error::end_of_stream)
                {
                    self->closeSession();
                    return;
                }

                // 主动关闭 socket 引发的取消：正常退出流程的一部分，静默返回
                if (ec == boost::asio::error::operation_aborted)
                {
                    return;
                }

                // 请求体上限：Content-Length 在「解析请求头」阶段就被 Beast 校验，
                // 超限会在这里拿到 body_limit，必须回 413 而不是直接断连
                if (ec == boost::beast::http::error::body_limit)
                {
                    Utils::Out::Release::outWarn("HTTP 请求体超过上限（Content-Length 超限），返回 413");
                    // 对端很可能还在灌数据：先排空再关，避免 RST 把 413 冲掉
                    self->drainAfterReply = true;
                    self->httpReplay(ErrorBody("payload too large"),
                                     boost::beast::http::status::payload_too_large);
                    return;
                }

                // 请求头上限：回 431（Request Header Fields Too Large）再关，
                // 不要再让客户端对着「连接被重置」猜原因
                if (ec == boost::beast::http::error::header_limit)
                {
                    Utils::Out::Release::outWarn("HTTP 请求头超过上限，返回 431");
                    self->drainAfterReply = true; // 对端可能还有头没发完：先排空再关
                    self->httpReplay(ErrorBody("request header fields too large"),
                                     boost::beast::http::status::request_header_fields_too_large);
                    return;
                }

                // 连接错误 / 报文非法 / 头过大：流已经不可用，只能关连接
                if (ec)
                {
                    Utils::Out::Release::outWarn("HTTP 读取请求头失败：" + ec.message());
                    self->errCloseSession();
                    return;
                }

                // 把请求头里的信息落到上下文里（业务层只认 Url）
                // 注意：method_string() / target() 返回 beast 的
                // string_view， 不能直接拿去构造 std::string（不同 Boost
                // 版本不保证可转换）， 统一用 assign(指针, 长度) 复制
                auto& req = self->parser->get();
                const auto methodView = req.method_string();
                const auto targetView = req.target();
                self->url.headers = BuildRawHeaders(req); // 原始请求头：起始行 + 字段 + 结尾空行，业务层可直接读

                // 客户端 IP：默认取 socket 对端地址；开了 trustProxy 时优先用
                // X-Forwarded-For（最左一段）/ X-Real-IP，两者都没有才回退对端地址
                {
                    boost::system::error_code ipEc;
                    const auto peer = self->socket.remote_endpoint(ipEc);
                    // 注意：Boost 1.92 起 address::to_string() 只有无参重载（带 error_code 的被移除了）
                    const std::string socketIP = ipEc ? std::string("0.0.0.0") : peer.address().to_string();
                    self->url.requestIP = ResolveClientIP(req, socketIP, self->trustProxy);
                }
                self->url.method.assign(methodView.data(), methodView.size());
                self->url.target.assign(targetView.data(), targetView.size());
                self->url.version = req.version();
                self->url.keep_alive = req.keep_alive();
                self->updateTime();

                // 没有 body（GET、Content-Length: 0）→ 直接进业务
                if (self->parser->is_done())
                {
                    self->handleToWork();
                    return;
                }

                if (req[boost::beast::http::field::expect] == "100-continue")
                {
                    auto cont = std::make_shared<boost::beast::http::response<boost::beast::http::empty_body>>(
                        boost::beast::http::status::continue_, self->url.version ? self->url.version : 11);
                    boost::beast::http::async_write(self->socket, *cont,
                                                    [self, cont](boost::system::error_code wec, std::size_t)
                                                    {
                                                        if (wec || self->isClosed())
                                                        {
                                                            return;
                                                        }
                                                        self->readBody();
                                                    });
                    return;
                }

                // 有 body（Content-Length > 0 或 Transfer-Encoding:
                // chunked）→ 继续读
                self->readBody();
            });
    }

    /// @brief      读取消息体
    /// @details    两段式读取的第二段：在同一个 parser 上续读，读完（含 chunked 解码）后进业务
    /// @warning    判断「要不要读 body」必须用 parser->is_done()，不能用 Content-Length ——
    ///             chunked 请求根本没有这个头
    void HttpSession::readBody()
    {
        updateTime();

        // 保活
        auto self = getSession();

        // 读取http body
        boost::beast::http::async_read(socket, buffer, *parser,
                                       [self](boost::system::error_code ec, std::size_t)
                                       {
                                           // 期间已经进入关闭流程：结果不再有意义
                                           if (self->isClosed())
                                           {
                                               return;
                                           }

                                           // 请求体超过 parser->body_limit()：剩余 body 还在流里，只能回 413
                                           // 后断开 （parser->is_done() 为 false，httpReplay 会自动不复用连接）
                                           if (ec == boost::beast::http::error::body_limit)
                                           {
                                               Utils::Out::Release::outWarn("HTTP 请求体超过上限，返回 413");
                                               // 剩余 body 还在路上：先排空再关，避免 RST 把 413 冲掉
                                               self->drainAfterReply = true;
                                               self->httpReplay(ErrorBody("payload too large"),
                                                                boost::beast::http::status::payload_too_large);
                                               return;
                                           }

                                           // 对端在发 body 的过程中正常关闭
                                           if (ec == boost::beast::http::error::end_of_stream)
                                           {
                                               self->closeSession();
                                               return;
                                           }

                                           // 主动关闭 socket 引发的取消：正常退出流程的一部分，静默返回
                                           if (ec == boost::asio::error::operation_aborted)
                                           {
                                               return;
                                           }

                                           if (ec)
                                           {
                                               Utils::Out::Release::outWarn("HTTP 读取请求体失败：" + ec.message());
                                               self->errCloseSession();
                                               return;
                                           }

                                           // chunked 已由 Beast 解码，这里拿到的是完整明文
                                           self->url.body = self->parser->get().body();
                                           self->updateTime();
                                           self->handleToWork();
                                       });
    }

    /// @brief      处理请求
    /// @details    置忙标记后调用业务回调；回调返回后不做任何事：
    ///             已回包的，由业务那次投递完成发送；还没回包的，保持忙状态等业务层补发
    /// @warning    回调在 IO 线程内执行，业务里禁止阻塞
    void HttpSession::handleToWork()
    {
        // 标记忙碌：请求处理期间（包括等待业务异步回包）不允许被巡检线程关掉
        busy.store(true, std::memory_order_relaxed);
        busySince.store(Utils::Time::nowTime());   // 巡检靠它判断"忙了多久"
        updateTime();

        // 回调没设置：不能把连接挂死在这里，直接回 500
        if (HHF == nullptr)
        {
            Utils::Out::Release::outErr("未设置 HTTP 业务回调函数，返回 500");
            httpReplay(ErrorBody("handler not set"), boost::beast::http::status::internal_server_error);
            return;
        }

        try
        {
            // 回调内部若调用 httpAsyncReplay，投递的任务会在本函数返回后立即执行
            (*HHF)(getSession(), url);
        }
        catch (const std::exception& e)
        {
            Utils::Out::Release::outErr("HTTP 业务回调抛出异常：" + std::string(e.what()));
            // 若业务已经先回过一次包，httpReplay 内部的 replied 判定会丢弃这次重复响应
            httpReplay(ErrorBody("internal error"), boost::beast::http::status::internal_server_error);
        }
        catch (...)
        {
            Utils::Out::Release::outErr("HTTP 业务回调抛出未知异常");
            httpReplay(ErrorBody("internal error"), boost::beast::http::status::internal_server_error);
        }

        // 回调返回后这里不再做任何事：
        //   · 业务已经在回调内调用过 httpAsyncReplay → 那次投递会紧接着执行并完成发送
        //   · 业务还没回包 → busy 保持 true，等业务层稍后用 httpAsyncReplay 补发
        //     （巡检线程不会按空闲超时杀掉忙会话）
    }

    /// @brief      发送 HTTP 响应报文
    /// @details    组报文 → 异步写 → 写完按 keep-alive 决定复用连接还是关闭
    /// @param[in] body 响应体（可为空：空串即 Content-Length: 0）
    /// @param[in] st 状态码
    /// @return     报文已交给 socket 返回 Utils::ReturnCode::Success；
    ///             会话关闭中返回 Inactive；本条请求已经回过包返回 AlreadyExists
    /// @warning    每条请求只回一次包：重复调用会把两条响应拼到同一条流上，报文会直接乱掉
    Utils::ReturnCode HttpSession::httpReplay(const std::string& body, boost::beast::http::status st)
    {
        return httpReplayImpl(body, st, {});
    }

    /// @brief      发送 HTTP 响应（可带自定义响应头）
    /// @details    与两参版本等价，只是把 headers 一并写进报文
    /// @param[in] body 响应体（可为空：空串即 Content-Length: 0）
    /// @param[in] st 状态码
    /// @param[in] headers 额外响应头（同名覆盖库内默认头）
    /// @return     报文已交给 socket 返回 Utils::ReturnCode::Success；
    ///             会话关闭中返回 Inactive；本条请求已经回过包返回 AlreadyExists
    /// @warning    必须在 IO 线程内调用；业务线程请用带 headers 的 httpAsyncReplay
    /// @note
    Utils::ReturnCode HttpSession::httpReplay(const std::string& body, boost::beast::http::status st,
                                              const ResponseHeaders& headers)
    {
        return httpReplayImpl(body, st, headers);
    }

    /// @brief      发送 HTTP 响应（可带自定义响应头）
    /// @details    组报文 → 异步写 → 写完按 keep-alive 决定复用连接还是关闭；
    ///              headers 在库内默认头之后逐条写入，同名项覆盖默认值
    /// @param[in] body 响应体（可为空：空串即 Content-Length: 0）
    /// @param[in] st 状态码
    /// @param[in] headers 额外响应头（Set-Cookie / X-Request-Id / X-Cache ...）
    /// @return     报文已交给 socket 返回 Utils::ReturnCode::Success；
    ///             会话关闭中返回 Inactive；本条请求已经回过包返回 AlreadyExists
    /// @warning    每条请求只回一次包：重复调用会把两条响应拼到同一条流上，报文会直接乱掉
    /// @note
    Utils::ReturnCode HttpSession::httpReplayImpl(const std::string& body, boost::beast::http::status st,
                                                  const ResponseHeaders& headers)
    {
        if (isClosed())
        {
            Utils::Out::Debug::outDebug("会话关闭中，此次发送不发送");
            return Utils::ReturnCode::Inactive;
        }

        // 一条请求只允许写出一条响应报文
        if (replied.exchange(true))
        {
            Utils::Out::Release::outWarn("本次 HTTP 请求已经回过包，忽略重复响应");
            return Utils::ReturnCode::AlreadyExists;
        }

        // 只有请求体读完才允许复用连接：提前拒绝（413）时流里还有未读数据，必须关
        const bool keep =
            url.keep_alive && parser && parser->is_done() && !closeAfterReply.load(std::memory_order_relaxed);

        // 报文对象必须活到写完成，用 shared_ptr 交给 lambda 持有；
        // 版本回显请求的版本，HTTP/1.0 的客户端不认 1.1 的默认复用语义
        auto res = std::make_shared<boost::beast::http::response<boost::beast::http::string_body>>(
            st, url.version ? url.version : 11);

        // 构建报文
        res->set(boost::beast::http::field::server, "CommonNetHttpServer");
        res->set(boost::beast::http::field::content_type, "application/json; charset=utf-8");
        // 允许跨域：前端（Vue / React）直连本服务时需要
        res->set("Access-Control-Allow-Origin", "*");
        res->set("Access-Control-Allow-Headers", "Content-Type, Authorization");
        res->set("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS");

        // 业务自定义响应头：逐条写入，同名时覆盖上面这些默认值（Beast 的 set() 语义）
        // 典型用途：Set-Cookie（登录）、X-Request-Id（链路追踪）、X-Cache（缓存命中）
        for (const auto& header : headers)
        {
            if (!header.first.empty())
            {
                res->set(header.first, header.second);
            }
        }

        // 消息体复制到发送里
        res->body() = body;

        // 用 API 设置复用意愿：会按版本自动写/省略 Connection 头，不要手写
        res->keep_alive(keep);

        // 根据 body 自动计算 Content-Length（必须在 body 赋值之后调用）
        res->prepare_payload();

        updateTime();

        // 保活：报文对象与自身都要活到写完成
        auto self = getSession();

        boost::beast::http::async_write(socket, *res,
                                        [self, res](boost::system::error_code ec, std::size_t)
                                        {
                                            // 无论成功还是失败，这条请求到这里都处理完了
                                            self->busy.store(false, std::memory_order_relaxed);
                                            self->busySince.store(0);
                                            self->updateTime();

                                            if (ec)
                                            {
                                                Utils::Out::Release::outErr("HTTP 发送响应失败：" + ec.message());
                                                self->errCloseSession();
                                                return;
                                            }

                                            // 报文里说了不复用（或客户端要求关闭）→ 关连接
                                            if (!res->keep_alive())
                                            {
                                                // 提前拒绝（413 / 431）：响应已写出，但对端可能还在灌数据，
                                                // 直接 close 会因未读数据回 RST，客户端就看不到这条响应了
                                                if (self->drainAfterReply)
                                                {
                                                    self->drainThenClose();
                                                    return;
                                                }
                                                self->closeSession();
                                                return;
                                            }

                                            // 关闭流程可能在本响应写出期间被触发（空闲巡检 / 服务器 stop）
                                            if (self->isClosed())
                                            {
                                                return;
                                            }

                                            // 复用连接：继续读下一条请求
                                            self->start();
                                        });

        // 报文已经交给 socket，剩下的由写完成回调推进
        return Utils::ReturnCode::Success;
    }

    /// @brief      线程安全地回复响应
    /// @details    任意线程均可调用，内部 post 到 IO 线程执行，避免跨线程碰 socket / parser
    /// @param[in] body 响应体（空串会被忽略）
    /// @warning    会话已关闭、或当前没有请求在等回包时，本次调用被丢弃
    /// @note
    void HttpSession::httpAsyncReplay(unsigned long long seq, const std::string& body, boost::beast::http::status st)
    {
        httpAsyncReplay(seq, body, st, {});
    }

    /// @brief      线程安全地回复响应（可带自定义响应头）
    /// @details    任意线程均可调用，内部 post 到 IO 线程执行，避免跨线程碰 socket / parser
    /// @param[in] seq 请求号（必须用回调里给的 url.seq）
    /// @param[in] body 响应体（空串会被忽略）
    /// @param[in] st 状态码
    /// @param[in] headers 额外响应头（Set-Cookie / X-Request-Id / X-Cache ...）
    /// @warning    会话已关闭、或当前没有请求在等回包时，本次调用被丢弃
    /// @note
    void HttpSession::httpAsyncReplay(unsigned long long seq, const std::string& body, boost::beast::http::status st,
                                      const ResponseHeaders& headers)
    {
        // 注意：空 body 是合法响应（Content-Length: 0），不再被丢弃。
        // 「暂不回包」请用「回调里什么都不做」表达，而不是传空串。
        auto self = getSession();

        boost::asio::post(socket.get_executor(),
                          [self, seq, body, st, headers]()
                          {
                              // 会话已关闭（超时、对端断开、服务器停止）→ 丢弃
                              if (self->isClosed())
                              {
                                  return;
                              }

                              // 关键：迟到/重复的回包不能拿去答下一条请求
                              if (seq != self->reqSeq.load(std::memory_order_relaxed))
                              {
                                  Utils::Out::Release::outWarn("HTTP 异步回包序号不匹配（迟到回包），已丢弃");
                                  return;
                              }

                              // 当前没有请求在等回包，或这条请求已经回过包 → 丢弃，避免重复响应
                              if (!self->busy.load(std::memory_order_relaxed) ||
                                  self->replied.load(std::memory_order_relaxed))
                              {
                                  return;
                              }

                              self->httpReplayImpl(body, st, headers);
                          });
    }

    /// @brief      兼容接口：按"当前请求"回包
    /// @details    等价于 httpAsyncReplay(reqSeq, body, 200)，供旧代码/文档里的单参写法使用
    /// @warning    迟到回包可能被当成下一条请求的响应，新代码请用带 seq 的重载
    /// @note
    void HttpSession::httpAsyncReplay(const std::string& body)
    {
        httpAsyncReplay(reqSeq.load(std::memory_order_relaxed), body, boost::beast::http::status::ok);
    }

    /// @brief  标记本次响应发完就关闭连接
    /// @details 空闲巡检给超时会话回 408 时使用：既把提示发出去，又保证回完就断开
    /// @note   线程安全（原子标志）
    void HttpSession::markCloseAfterReply()
    {
        closeAfterReply.store(true, std::memory_order_relaxed);
    }

    /// @brief 获得自身指针
    /// @return 返回自己的共享指针（static_pointer_cast 不做运行时校验，正常不会为空）
    /// @warning 仅在对象由 shared_ptr 持有时可用
    /// @note
    std::shared_ptr<HttpSession> HttpSession::getSession()
    {
        return std::static_pointer_cast<HttpSession>(shared_from_this());
    }

    /// @brief 正常的关闭连接
    /// @details 走基类的优雅关闭；会话表里的清理由服务器的巡检线程按 isClosed() 回收
    void HttpSession::closeSession()
    {
        // 基类：置停止标志 + 优雅关闭（socket 关掉时回调 derivedToClose）
        Session::closeSession();
    }

    /// @brief 出错关闭的实际执行体
    void HttpSession::closeWithError()
    {
        Session::errToClose();
    }

    /// @brief 错误的关闭连接
    /// @details 走基类的出错关闭：直接清空并关闭，不等队列发完
    void HttpSession::errCloseSession()
    {
        auto self = getSession();
        boost::asio::post(socket.get_executor(), [self]() { self->closeWithError(); });
    }

    /// @brief      半关闭发送方向后把残余请求数据读掉，再关连接
    /// @details    用于「提前拒绝」场景（413 请求体超限 / 431 请求头超限）：
    ///              响应已经写出，但对端可能还在灌数据。直接 close 会因为接收缓冲里
    ///              仍有未读字节而让内核回 RST，客户端常常只看到连接被重置。
    ///              做法：shutdown(send) 先把 FIN 排在响应字节之后，再把剩余数据读干净
    ///              （有上限），最后正常关闭，客户端就能稳定收到状态码。
    /// @warning    仅 IO 线程内调用
    /// @note       上限 16MB，防止恶意客户端无限灌数据拖死连接
    void HttpSession::drainThenClose()
    {
        boost::system::error_code ec;
        socket.shutdown(boost::asio::ip::tcp::socket::shutdown_send, ec);

        drainRemaining = 16 * 1024 * 1024;
        drainStep();
    }

    /// @brief 排空的一步：读一块丢弃，继续；EOF / 出错 / 到上限就真正关闭
    /// @note  仅 IO 线程内调用
    void HttpSession::drainStep()
    {
        if (isClosed() || drainRemaining == 0)
        {
            closeSession();
            return;
        }

        auto self = getSession();
        socket.async_read_some(boost::asio::buffer(drainBuf),
                               [self](boost::system::error_code ec, std::size_t n)
                               {
                                   if (ec)
                                   {
                                       // EOF（对端发完并关闭）或读错误：可以直接关了
                                       self->closeSession();
                                       return;
                                   }
                                   self->drainRemaining = (n >= self->drainRemaining) ? 0 : self->drainRemaining - n;
                                   self->drainStep();
                               });
    }

    //========== HttpServer ==========


} // namespace Net::Server::HttpServer
