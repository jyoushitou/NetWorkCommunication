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

#include "HttpServer.h"
#include "HttpUtil.h"

namespace Net::Server::HttpServer
{
    /// @brief      构造函数
    /// @details    初始化 HTTP 监听器（open / reuse_address / bind / listen）
    /// @param[in] io 存储 io_context
    /// @param[in] ep 监听地址，只有地址部分生效
    /// @param[in] epHttp http的监听端点，HTTP 端口由 epHttp 决定
    /// @warning    bind / listen 失败会抛 boost::system::system_error（与基类一致）
    /// @note       传给基类的端点端口被改成 0（系统分配临时端口）：基类的 acceptor
    ///             本模块不使用，这样即使 ep 的端口与 http 端口相同也不会冲突
    HttpServer::HttpServer(boost::asio::io_context& io, boost::asio::ip::tcp::endpoint ep,
                           boost::asio::ip::tcp::endpoint epHttp, std::shared_ptr<HttpHandleFunction> HHF,
                           std::shared_ptr<HandleFunction> HF, long long timeOut, long long httpTimeOut,
                           long long checkTime, long long httpCheckTime, int maxSendBufLen, int maxHttpSendBufLen,
                           long long sessionTimeOut, long long httpSessionTimeOut, int maxHttpHeaderLen,
                           int maxConnections)
        : Server(io, boost::asio::ip::tcp::endpoint(ep.address(), 0), HF, timeOut, checkTime, maxSendBufLen,
                 sessionTimeOut),
          epHttp(epHttp),
          httpAcceptor(io)
    {
        // 打开 HTTP 监听器（端口由 epHttp 决定；基类的 acceptor 只是占位，绑在端口 0 上）
        boost::system::error_code openEc;
        if (!openHttpAcceptor(openEc))
        {
            throw boost::system::system_error(openEc, "HttpServer: 打开监听端口失败");
        }

        // 设置HHF回调
        this->HHF = HHF;

        // 判断是否设置了业务回调
        if (this->HHF == nullptr)
        {
            Utils::Out::Release::outErr("未设置 HTTP 业务回调函数，收到的请求将统一返回 500");
        }

        // 设置超时时间
        this->httpTimeOut = (httpTimeOut > 0) ? httpTimeOut : 60;

        // 设置巡检时间
        this->httpCheckTime = (httpCheckTime > 0) ? httpCheckTime : 60;

        // 设置会话忙时最多超时挨踢时间（非正数回退为 60 秒）
        if (httpSessionTimeOut <= 0)
        {
            Utils::Out::Release::outWarn("httpSessionTimeOut 非法（" + std::to_string(httpSessionTimeOut) +
                               "），已回退为默认 60 秒");
        }
        this->httpSessionTimeOut = (httpSessionTimeOut > 0) ? httpSessionTimeOut : 60;

        // 判断httpTimeOut、httpCheckTime是否合法
        if (httpTimeOut <= 0 || httpCheckTime <= 0)
        {
            Utils::Out::Release::outWarn("httpTimeOut / httpCheckTime 非法，已回退为默认 60 秒");
        }

        // 初始化每个 session 的请求头 / 请求体上限
        this->maxHttpSendBufLen = (maxHttpSendBufLen > 0) ? maxHttpSendBufLen : 1024 * 1024 * 10;
        this->maxHttpHeaderLen = (maxHttpHeaderLen > 0) ? maxHttpHeaderLen : 1024 * 8;

        // 最大并发连接数（非正数视为不限制）
        this->maxConnections = maxConnections;

        // 判断maxHttpSendBufLen是否合法
        if (maxHttpSendBufLen <= 0)
        {
            Utils::Out::Release::outWarn("maxHttpSendBufLen 非法，已回退为默认1024*1024*10");
        }

        httpRunning.store(false);

        httpAcceptorConnectionCount = 0;

        Utils::Out::Release::outMsg("HTTP 服务器初始化完成");
    }

    /// @brief      打开 HTTP 监听器
    /// @details    open / reuse_address / bind / listen；构造与 start() 共用
    /// @param[out] ec 失败原因
    /// @return      已打开（或本次打开成功）返回 true
    /// @note        幂等：已经打开时直接返回 true，不重复 bind
    bool HttpServer::openHttpAcceptor(boost::system::error_code& ec)
    {
        if (httpAcceptor.is_open())
        {
            ec.clear();
            return true;
        }

        httpAcceptor.open(epHttp.protocol(), ec);
        if (ec)
        {
            return false;
        }

        httpAcceptor.set_option(boost::asio::ip::tcp::acceptor::reuse_address(true), ec);
        if (ec)
        {
            return false;
        }

        httpAcceptor.bind(epHttp, ec);
        if (ec)
        {
            return false;
        }

        httpAcceptor.listen(boost::asio::socket_base::max_listen_connections, ec);
        if (ec)
        {
            return false;
        }

        return true;
    }

    /// @brief      析构函数
    /// @details    先 stop() 停服并关闭监听器与全部会话，再 join 巡检线程
    /// @note       基类 Server 的析构随后自动执行（其中会再调一次基类 stop()，幂等且无副作用）
    HttpServer::~HttpServer()
    {
        // 判断session现在连接数，不影响正常析构
        if (!httpSessions.empty())
        {
            Utils::Out::Release::outErr("HttpSessions仍有" + std::to_string(httpSessions.size()) + "个会话未关闭");
        }

        // 先触发停止：置 httpRunning=false 并关闭 acceptor / 会话
        // 析构阶段 selfWeak 已经 lock 不到指针，stop() 内部会走同步关闭分支
        stop();

        // 回收巡检线程（stop() 已置标志并 notify，线程会自行退出循环）
        if (httpClearSessionThread.joinable())
        {
            httpClearSessionThread.join();
        }
    }

    /// @brief 启动
    /// @details 置 httpRunning、绑定 selfWeak（巡检线程与 stop() 靠它保活），
    ///          随后启动巡检线程并开始 accept
    /// @warning 会启动一个巡检线程；调用者必须已经用 shared_ptr 持有本对象
    /// @note 幂等：已在运行时只打印提示；stop() 后重启会先 join 掉上一轮的巡检线程
    void HttpServer::start()
    {
        // 判断是否已经启动（幂等：已在运行时只打印提示）
        if (httpRunning.load())
        {
            Utils::Out::Release::outWarn("HTTP 服务器已经在运行监听了");
            return;
        }

        // stop() 后重启：先回收上一轮的巡检线程。
        // 给 joinable 的 std::thread 赋值会直接 std::terminate()，在这里兜住。
        if (httpClearSessionThread.joinable())
        {
            httpClearSessionThread.join();
        }

        // 重新打开 HTTP 监听器（stop() 关过它，这里重开才支持重启）
        boost::system::error_code ec;
        if (!openHttpAcceptor(ec))
        {
            Utils::Out::Release::outErr("HTTP 监听失败：" + ec.message());
            throw boost::system::system_error(ec, "HttpServer监听失败");
        }

        // 将运行状态置为true
        httpRunning.store(true);

        try
        {
            // 基类的 selfWeak 在这里指向本对象（Server 继承自 enable_shared_from_this<Server>，
            // 这里向下转型后存入基类的 weak_ptr，巡检线程与 stop() 都靠它安全保活）
            selfWeak = std::static_pointer_cast<HttpServer>(shared_from_this());

            // 创建巡检线程
            httpClearSessionThread = std::thread(&HttpServer::clearHttpSession, this);

            // 开始接受连接
            startAccept();
        }
        catch (...)
        {
            // 置为false
            httpRunning.store(false);
            // 唤醒监控线程
            queueHttpCV.notify_all();
            if (httpClearSessionThread.joinable())
            {
                httpClearSessionThread.join();
            }

            // 继续向上抛出异常
            throw;
        }
    }

    /// @brief      开始接受连接
    /// @details    在 io_context 线程中被调用，异步等待并接受客户端连接，
    ///             为每个新连接创建对应的 HttpSession（关闭 NoDelay）后继续接受下一个连接
    /// @warning    须在 io_context 运行后调用；acceptor 被关闭导致的取消错误会静默忽略
    /// @note       accept 失败时按指数退避重试（上限 5s），服务器已停止则不再重试
    void HttpServer::startAccept()
    {
        // 保活 HttpServer 自身（基类 selfWeak 里存的正是本对象）
        auto self = std::static_pointer_cast<HttpServer>(selfWeak.lock());

        if (!self || !httpRunning.load())
        {
            return;
        }

        // 创建一个 socket 用于 accept
        auto sock = std::make_shared<boost::asio::ip::tcp::socket>(*ioc);

        // 异步等待并接受新连接
        httpAcceptor.async_accept(
            *sock,
            [this, self, sock](boost::system::error_code ec)
            {
                // 服务器已停止：acceptor 被主动关闭导致的取消错误是正常退出流程的一部分
                if (!httpRunning.load())
                {
                    return;
                }

                if (ec)
                {
                    // 主动关闭监听器引发的取消：正常退出，不必刷错误日志
                    if (ec != boost::asio::error::operation_aborted)
                    {
                        if (ec == boost::asio::error::bad_descriptor)
                        {
                            Utils::Out::Release::outWarn("HTTP 监听器已失效，停止 accept：" + ec.message());
                            {
                                std::lock_guard<std::mutex> lock(queueHttpMutex);
                                httpRunning.store(false);
                            }
                            // 唤醒监控线程
                            queueHttpCV.notify_all();
                            return;
                        }
                        Utils::Out::Release::outWarn("HTTP accept 错误: " + ec.message());
                    }

                    // 记录重试次数
                    httpAcceptorConnectionCount++;
                    const unsigned shift = (std::min)(httpAcceptorConnectionCount, 6u);
                    const long long delayMs = (std::min)(5000LL, 100LL << shift);

                    // 按退避时长重试（100ms → 200ms → … 上限 5s），避免出错时空转把 CPU 打满
                    auto timer = std::make_shared<boost::asio::steady_timer>(*ioc, std::chrono::milliseconds(delayMs));
                    timer->async_wait(
                        [this, self, timer](const boost::system::error_code&)
                        {
                            if (httpRunning.load())
                            {
                                startAccept();
                            }
                        });
                    return;
                }

                // 连接数上限：达到上限就立刻关掉这条新连接，避免句柄/内存被吃光
                if (maxConnections > 0 && httpSessions.size() >= static_cast<std::size_t>(maxConnections))
                {
                    Utils::Out::Release::outWarn("HTTP 连接数已达上限 " + std::to_string(maxConnections) + "，拒绝新连接");
                    boost::system::error_code ignored;
                    sock->close(ignored);
                    startAccept();
                    return;
                }

                // HttpSession 继承自 enable_shared_from_this，必须用 shared_ptr 管理
                // 构造函数按值接收 socket，需 std::move(*sock)；
                // 第 5 个参数是基类的发送队列上限（HTTP 不使用，用具名常量标明语义）
                auto session = std::make_shared<HttpSession>(*ioc, std::move(*sock), HHF, httpTimeOut,
                                                            kBaseSendQueueUnused, maxHttpHeaderLen, maxHttpSendBufLen,
                                                            trustProxy); // 把「是否信任代理头」快照给会话
                // 开启 TCP_NODELAY（禁用 Nagle，小包立即发送）
                session->offNoDelay();
                // 将session放入会话表，由巡检线程统一回收
                httpSessions.push_back(session);
                // 启动 HTTP 读循环
                session->start();

                // 成功一次就把退避计数清零
                httpAcceptorConnectionCount = 0;
                // 继续接受下一个连接
                startAccept();
            });
    }

    /// @brief      巡检线程主体
    /// @details    按 httpCheckTime 周期睡眠（可被 stop() 立即唤醒），醒来后 post 到 io_context：
    ///             对超时会话发送提示并关闭，随后移除已关闭的会话
    /// @warning    在独立线程中运行，禁止直接访问只在 IO 线程内读写的 httpSessions
    /// @note       每轮都通过 selfWeak 取保活指针，取不到说明 HttpServer 已析构，直接退出
    void HttpServer::clearHttpSession()
    {
        // 服务器运行期间循环巡检（httpRunning=false 后退出循环）
        while (httpRunning.load())
        {
            {
                // 创建锁变量
                std::unique_lock<std::mutex> lock(queueHttpMutex);

                // 拿到锁后再确认一次运行状态
                if (!httpRunning.load())
                {
                    break;
                }

                // 先在锁内等一轮；被 stop() 唤醒时立即退出，不必等满周期
                queueHttpCV.wait_for(lock, std::chrono::seconds(httpCheckTime),
                                     [this]() { return !httpRunning.load(); });
                if (!httpRunning.load())
                {
                    break;
                }
            }

            // 获取其保活指针
            auto self = std::static_pointer_cast<HttpServer>(selfWeak.lock());
            if (!self)
            {
                return;
            }

            // post 到 io_context，在 IO 线程内清理失效会话（避免跨线程直接改 httpSessions）
            boost::asio::post(*ioc,
                              [this, self]()
                              {
                                  // 逐个会话检查
                                  for (auto& it : httpSessions)
                                  {
                                      if (!it)
                                      {
                                          continue;
                                      }

                                      // 正在等业务回包的会话不能按空闲超时杀掉：业务可能只是慢但是不能无限期等待
                                      if (it->busing())
                                      {
                                          if (it->busyTimedOut(httpSessionTimeOut))
                                          {
                                              Utils::Out::Release::outErr("HTTP 会话等待业务回包超时，返回503");
                                              it->markCloseAfterReply();
                                              if (it->httpReplay(ErrorBody("busing timeout"),
                                                                 boost::beast::http::status::service_unavailable) !=
                                                  Utils::ReturnCode::Success)
                                              {
                                                  it->closeSession();
                                              }
                                          }
                                          continue;
                                      }

                                      if (!it->timeOut())
                                      {
                                          continue;
                                      }

                                      try
                                      {
                                          // 标记「回完就关」，再回一条 408（写出完成后由回调关闭连接）
                                          it->markCloseAfterReply();

                                          // 回不出去（上一条响应还卡在 socket 里没写完）→ 直接断，
                                          // 否则这条连接会永远留在会话表里
                                          if (it->httpReplay(ErrorBody("request timeout"),
                                                             boost::beast::http::status::request_timeout) !=
                                              Utils::ReturnCode::Success)
                                          {
                                              it->closeSession();
                                          }
                                      }
                                      catch (const std::exception& e)
                                      {
                                          Utils::Out::Release::outErr("HTTP 空闲超时回包失败：" + std::string(e.what()));
                                          it->closeSession();
                                      }
                                      catch (...)
                                      {
                                          Utils::Out::Release::outErr("HTTP 空闲超时回包出现未知错误");
                                          it->closeSession();
                                      }
                                  }

                                  // 检查是否关闭
                                  for (auto iter = httpSessions.begin(); iter != httpSessions.end();)
                                  {
                                      if (!(*iter) || (*iter)->isClosed())
                                      {
                                          // 避免悬空的迭代器
                                          iter = httpSessions.erase(iter);
                                          // 避免后面自增
                                          continue;
                                      }
                                      ++iter;
                                  }
                              });
        }
    }

    /// @brief      停止服务
    /// @details    置 httpRunning=false 并 notify_all 唤醒巡检线程，再 post 到 IO 线程关闭监听器与全部会话
    /// @warning    调用后服务器不再接受新连接，须重新构造使用
    /// @note       幂等，可重复调用；HttpServer 尚未 start()（selfWeak 为空）或正在析构时直接同步关闭
    void HttpServer::stop()
    {
        {
            // 加锁
            std::lock_guard<std::mutex> lock(queueHttpMutex);
            // 无条件置停止标志（幂等；这里绝不做任何"闸门"早退，否则关闭动作会被跳过）
            httpRunning = false;
        }

        // 唤醒正在周期等待的巡检线程，让它立即退出等待
        queueHttpCV.notify_all();

        // 保活，不保存引用
        auto self = std::static_pointer_cast<HttpServer>(selfWeak.lock());

        // 从未启动过 / 正在析构 / IO 线程已停：投递出去也没人执行 → 就地同步关闭
        if (!self || ioc->stopped())
        {
            closeHttpAll();
            return;
        }

        // post 到 IO 线程执行关闭动作（关的是 HTTP 自己的监听器与会话表）
        boost::asio::post(*ioc, [this, self]() { closeHttpAll(); });
    }

    /// @brief 关闭监听器与全部会话
    /// @details 关闭 acceptor 后逐个通知会话关闭，最后清空会话表
    /// @warning 只能在 IO 线程内调用（析构阶段除外：那时 IO 线程已经不再运行）
    /// @note 幂等
    void HttpServer::closeHttpAll()
    {
        // 关闭 acceptor，不再接受新连接
        boost::system::error_code ec;
        httpAcceptor.close(ec);

        // 循环通知每个会话关闭（closeSession 内部是投递关闭，本身线程安全）
        for (auto& session : httpSessions)
        {
            if (session)
            {
                session->closeSession();
            }
        }

        // 清理会话
        httpSessions.clear();
    }

} // namespace Net::Server::HttpServer
