/// @file        HttpSession.h
/// @brief       HTTP 服务端（基于 Boost.Beast，只做报文收发，不含路由）
/// @details     在 TCP 的 Session / Server 之上叠加一层 HTTP 协议处理：
///              解析请求 → 交给业务回调 → 业务通过会话接口回包。
///              路由、鉴权、业务分发一律不做：方法、目标（含 query）、请求体原样交给业务层。
/// @author      jyoushitou
/// @date        2026-09-16
/// @copyright   Copyright (c) 2026
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "NetConnection.h"
#include "NetServer.h"
#include "ReturnCode.h" // Utils::ReturnCode：httpReplay 的返回值（Success / Inactive / AlreadyExists）

/// @namespace  HttpServer
/// @brief      HTTP 服务端子模块
/// @details    在 TCP 的 Session / Server 之上叠加一层 HTTP 协议处理
/// @note
#include "HttpTypes.h"
#include "NetServer.h"

namespace Net::Server::HttpServer
{
    /// @brief      HTTP 会话
    /// @details    一条 TCP 连接上的 HTTP 请求循环：
    ///             读请求头 → （有 body 时）读请求体 → 业务回调 → 业务回包 →
    ///             keep-alive 则回到读请求头，否则关闭连接
    /// @warning    禁止持有裸指针，必须通过 shared_ptr 管理生命周期
    /// @warning    同一个 io_context 只允许由一个线程 run()：会话内部状态按单线程 IO 设计
    /// @note
    class HttpSession : public Net::Server::Session
    {
    public:
        /// @brief      构造函数
        /// @details    接管 socket，并把空闲超时与发送上限交给基类；随后记一次活动时间
        /// @param[in] io 存储 io_context
        /// @param[in] sock 已 accept 的连接 socket（内部 move 给基类）
        /// @param[in] HF TCP 侧回调（HTTP 链路不走基类的二进制消息，本模块不使用，
        ///            传 nullptr 即可；保留该参数只为与 Session 的构造签名保持对称）
        /// @param[in] timeout 空闲超时时间（秒，传 0 时基类回退为 60）
        /// @param[in] maxSendBufLen 发送队列积压上限（HTTP 不使用基类发送队列，仅为满足基类构造）
        /// @param[in] maxHttpSendBufLen 请求头 / 请求体的长度上限（非正数回退为 10MB）
        /// @warning    构造完成后必须马上交给 shared_ptr 持有，否则 start() 里的
        ///             shared_from_this() 会抛 std::bad_weak_ptr
        /// @param[in] trustProxy 是否信任代理头来判定客户端 IP（见 HttpServer::setTrustProxy）
        /// @note
        HttpSession(boost::asio::io_context& io, boost::asio::ip::tcp::socket sock,
                    std::shared_ptr<HttpHandleFunction> HF, long long timeout, int maxSendBufLen, int maxHttpHeaderLen,
                    int maxHttpSendBufLen, bool trustProxy = false);

        /// @brief      开始（或继续）读取下一条 HTTP 请求
        /// @details    重建解析器 → 清空请求上下文 → 异步读请求头；
        ///             响应写完且允许 keep-alive 时会被再次调用，构成请求循环
        /// @warning    须在连接建立后、且对象已由 shared_ptr 持有时调用
        /// @note       重写基类虚函数：不走基类「读 12 字节二进制头」的链路
        void start() override;

        /// @brief      发送 HTTP 响应报文
        /// @details    构造响应并异步写入 socket；写完按 keep-alive 决定复用连接还是关闭
        /// @param[in] body 响应体
        /// @param[in] st 状态码（默认 200）
        /// @return     报文已交给 socket 返回 Utils::ReturnCode::Success；
        ///             会话关闭中返回 Inactive；本条请求已经回过包、本次被丢弃返回 AlreadyExists
        /// @warning    必须在 IO 线程内调用；业务线程请用 httpAsyncReplay
        /// @note       每条请求只回一次包，重复调用会被丢弃；
        ///             请求体没读完时不会复用连接（提前拒绝也走这里）。
        ///             返回非 Success 时调用方可以据此关掉卡住的连接（空闲巡检就是这么做的）
        Utils::ReturnCode httpReplay(const std::string& body, boost::beast::http::status st = boost::beast::http::status::ok);

        /// @brief      发送响应（可带自定义响应头）
        /// @details    与上面两参版本完全相同，只是在写报文时额外追加 headers；
        ///              典型用途：Set-Cookie、X-Request-Id、X-Cache
        /// @param[in] body 响应体
        /// @param[in] st 状态码
        /// @param[in] headers 额外响应头（同名的库内默认头会被覆盖）
        /// @return     报文已交给 socket 返回 Utils::ReturnCode::Success；
        ///             会话关闭中返回 Inactive；本条请求已经回过包、本次被丢弃返回 AlreadyExists
        /// @warning    必须在 IO 线程内调用；业务线程请用带 headers 的 httpAsyncReplay
        /// @note        每条请求只回一次包，重复调用会被丢弃
        Utils::ReturnCode httpReplay(const std::string& body, boost::beast::http::status st,
                                     const ResponseHeaders& headers);

        /// @brief      线程安全地发送响应
        /// @details    任意线程均可调用，内部 post 到 IO 线程执行；
        ///             用于业务回调返回后，业务完成时主动回包
        /// @param[in] body 响应体（空串会原样发送，得到 Content-Length: 0 的响应）
        /// @warning    会话已关闭、或当前没有请求在等回包时，本次调用被丢弃
        /// @note
        void httpAsyncReplay(unsigned long long seq, const std::string& body,
                             boost::beast::http::status st = boost::beast::http::status::ok);

        /// @brief      线程安全地发送响应（可带自定义响应头）
        /// @details    任意线程均可调用，内部 post 到 IO 线程执行；用法同上面的三参版本，
        ///              只是额外把 headers 写进报文
        /// @param[in] seq 请求号（必须用回调里给的 url.seq）
        /// @param[in] body 响应体
        /// @param[in] st 状态码
        /// @param[in] headers 额外响应头（Set-Cookie / X-Request-Id / X-Cache ...）
        /// @warning    会话已关闭、或当前没有请求在等回包时，本次调用被丢弃
        /// @note
        void httpAsyncReplay(unsigned long long seq, const std::string& body, boost::beast::http::status st,
                             const ResponseHeaders& headers);

        /// @brief 兼容接口：按"当前请求"回包（等价于 httpAsyncReplay(reqSeq, body, 200)）
        /// @param[in] body 响应体（空串会原样发送）
        /// @warning 迟到回包有串请求风险，新代码请用带 seq 的版本
        /// @note
        void httpAsyncReplay(const std::string& body);

        /// @brief      标记「本次响应发完就关闭连接」
        /// @details    供服务器空闲巡检使用：既能把 408 之类的报文回给客户端，
        ///             又能保证回完就断开，不会把连接留在半死不活的状态
        /// @warning    只影响下一次 httpReplay 复不复用连接，不影响已经开始写出的报文
        /// @note       线程安全（原子标志）
        void markCloseAfterReply();

        /// @brief 正常的关闭连接
        /// @details 走基类的优雅关闭；会话表里的清理由服务器的巡检线程按 isClosed() 回收
        /// @warning 线程安全（内部 post 到 IO 线程）
        /// @note
        void closeSession() override;

        /// @brief 错误的关闭连接
        /// @details 走基类的出错关闭（不等发送队列，直接断开）
        /// @warning 线程安全（内部 post 到 IO 线程，与实现一致）
        /// @note
        void errCloseSession();

    private:
        /// @brief      处理请求
        /// @details    置忙标记后调用业务回调；回调是否已同步回包由 replied 标记判断
        /// @warning    回调在 IO 线程内执行，业务里禁止阻塞
        /// @note       仅 IO 线程内调用；回调返回后不再做任何事（回包与关闭都由回调触发）
        void handleToWork();

        /// @brief 实际组报文并异步写出的实现（带自定义响应头）
        /// @param[in] body 响应体
        /// @param[in] st 状态码
        /// @param[in] headers 额外响应头
        /// @return 报文已交给 socket 返回 Utils::ReturnCode::Success；
        ///         会话关闭中返回 Inactive；重复回包被丢弃返回 AlreadyExists
        /// @note   仅 IO 线程内调用
        Utils::ReturnCode httpReplayImpl(const std::string& body, boost::beast::http::status st,
                                         const ResponseHeaders& headers);

        /// @brief 响应写完后「先排空残余请求数据、再关连接」的开关
        /// @details 提前拒绝（413 请求体超限 / 431 请求头超限）时，对端可能还在灌数据；
        ///          此时直接 close 会因为接收缓冲里有未读字节而让内核回 RST，
        ///          客户端常常只看到连接被重置，看不到我们刚发出的状态码。
        bool drainAfterReply = false;

        /// @brief 排空阶段还能再丢弃多少字节（防止对端无限灌数据把内存/时间拖死）
        std::size_t drainRemaining = 0;

        /// @brief 排空阶段用的读缓冲
        std::array<char, 8192> drainBuf{};

        /// @brief 半关闭发送方向，然后把对端残余数据读掉，最后关连接
        /// @note 仅 IO 线程内调用
        void drainThenClose();

        /// @brief 排空的一步：读一块丢弃，继续；读到 EOF / 出错 / 到上限就真正关闭
        /// @note 仅 IO 线程内调用
        void drainStep();

        /// @brief      读取请求体
        /// @details    两段式读取的第二段：在同一个 parser 上续读，读完（含 chunked 解码）后进业务
        /// @warning    判断「要不要读 body」必须用 parser->is_done()，不能用 Content-Length ——
        ///             chunked 请求根本没有这个头
        /// @note       仅 IO 线程内调用
        void readBody();

        /// @brief 出错关闭的实际执行体
        void closeWithError();

        /// @brief 获得自身指针
        /// @return 返回自己的共享指针
        /// @warning 仅在对象由 shared_ptr 持有时可用
        /// @note
        std::shared_ptr<HttpSession> getSession();

        /// @brief 请求解析器（每条请求重建，避免上一条请求的状态残留）
        std::unique_ptr<boost::beast::http::request_parser<boost::beast::http::string_body>> parser;

        /// @brief 读缓冲（跟随连接复用，保存半包与多读的字节，任何时候都不要手动清空）
        boost::beast::flat_buffer buffer;

        /// @brief 本条请求是否已经回过包
        /// @details 一条请求只允许写出一条响应报文：重复写会把两条响应拼到同一条流上
        std::atomic<bool> replied = false;

        /// @brief 本次响应发完后是否关闭连接（空闲超时通知业务层用）
        std::atomic<bool> closeAfterReply = false;

        /// @brief 当前请求的上下文（业务层只读）
        Url url = Url{};

        /// @brief 是否信任 X-Forwarded-For / X-Real-IP（由 HttpServer 创建会话时传入）
        /// @details 关闭时 requestIP 一律取 TCP 对端地址；打开后优先取代理头
        bool trustProxy = false;

        /// @brief 业务回调
        std::shared_ptr<HttpHandleFunction> HHF = nullptr;

        /// @brief 请求体的长度上限
        int maxHttpSendBufLen = 0;

        /// @brief 记录请求头的长度上限（默认 8KB；请求头正常只有 1~2KB）
        int maxHttpHeadLen = 1024 * 8;

        /// @brief 该发送的请求
        std::atomic<unsigned long long> reqSeq{0};
    };


} // namespace Net::Server::HttpServer
