/// @file        HttpServer.h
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

/// @namespace  HttpServer
/// @brief      HTTP 服务端子模块
/// @details    在 TCP 的 Session / Server 之上叠加一层 HTTP 协议处理
/// @note
#include "HttpSession.h"

namespace Net::Server::HttpServer
{
    /// @brief      HTTP 接收服务端
    /// @details    只负责 accept 与生命周期管理，协议处理全部在 HttpSession 内完成：
    ///             accept 新连接 → 创建 HttpSession → 启动读循环；
    ///             另有一个巡检线程周期性关闭空闲超时的会话、回收已关闭的会话
    /// @warning    必须由 shared_ptr 持有（内部使用 shared_from_this() 保活异步回调）
    /// @warning    ep 只用于满足基类 Server 的构造（基类的 acceptor 本模块不使用）：
    ///             传给基类的端点端口被改成 0，由系统分配临时端口，因此 ep 的端口
    ///             与 http_port 相同也不会冲突
    /// @note
    class HttpServer : public Net::Server::Server
    {
    public:
        /// @brief      构造函数
        /// @details    完成 HTTP 监听器的 open / reuse_address / bind / listen
        /// @param[in] io 存储 io_context
        /// @param[in] ep 监听地址（只有地址部分生效，基类只把它当作地址来源）
        /// @param[in] epHttp HTTP 监听端点（地址与端口都生效）
        /// @param[in] HHF HTTP 业务回调（为空时所有请求回 500）
        /// @param[in] HF TCP 侧回调（HTTP 链路不使用，仅为兼容基类构造保留）
        /// @param[in] timeOut 基类会话的空闲超时（秒）
        /// @param[in] httpTimeOut HTTP 会话的空闲超时（秒）
        /// @param[in] checkTime 基类巡检周期（秒）
        /// @param[in] httpCheckTime HTTP 巡检周期（秒）
        /// @param[in] maxSendBufLen 基类发送队列上限（HTTP 链路不使用）
        /// @param[in] maxHttpSendBufLen 每个 HTTP 会话的请求头 / 请求体上限（字节）
        /// @warning    open / bind / listen 失败会抛 boost::system::system_error（与基类一致）；
        ///             非正数入参会回退为默认值并打印错误日志
        /// @note
        HttpServer(boost::asio::io_context& io, boost::asio::ip::tcp::endpoint ep,
                   boost::asio::ip::tcp::endpoint epHttp, std::shared_ptr<HttpHandleFunction> HHF = nullptr,
                   std::shared_ptr<HandleFunction> HF = nullptr, long long timeOut = 60, long long httpTimeOut = 60,
                   long long checkTime = 60, long long httpCheckTime = 60, int maxSendBufLen = 1024 * 1024 * 10,
                   int maxHttpSendBufLen = 1024 * 1024 * 10, long long sessionTimeOut = 60,
                   long long httpSessionTimeOut = 60, int maxHttpHeaderLen = 1024 * 8, int maxConnections = 1024);

        /// @brief 析构函数
        /// @details 置停止标志、关闭监听器与全部会话，再 join 巡检线程
        /// @note
        ~HttpServer() override;

        /// @brief  启动
        /// @details 等价于「开启 accept + 启动巡检线程」。这里故意隐藏基类的 start()（非虚），
        ///          避免有人误启动基类「二进制协议」的 accept 循环
        /// @warning 调用者必须已经用 shared_ptr 持有本对象
        /// @note    幂等：已在运行时只打印提示；stop() 后重启会先 join 掉上一轮的巡检线程
        void start() override;

        /// @brief      停止服务
        /// @details    置停止标志并 notify 唤醒巡检线程，再 post 到 IO 线程关闭监听器与全部会话
        /// @warning    调用后服务器不再接受新连接，须重新构造使用
        /// @note       幂等，可重复调用
        void stop() override;

        /// @brief      设置「是否用代理头判定客户端 IP」
        /// @details    默认 false：Url::requestIP 一律取 TCP 对端地址（直连场景，最可靠）。
        ///              设为 true 后，请求带 X-Forwarded-For 时取它最左边一段（原始客户端），
        ///              否则看 X-Real-IP，两个头都没有才回退到对端地址。
        /// @param[in] trust true = 信任 X-Forwarded-For / X-Real-IP
        /// @warning     **只有服务确实部署在可信反向代理之后才打开**：这两个头客户端可以随便伪造，
        ///              直接暴露公网时打开等于让任何人自报 IP（可用于刷限流、伪造审计日志）
        /// @note        在 start() 之前设置；对已 accept 的会话不生效（每个会话创建时快照一次）
        void setTrustProxy(bool trust) { trustProxy = trust; }

    private:
        /// @brief 关闭所有的Http
        void closeHttpAll();

        /// @brief 打开 HTTP 监听器（open / reuse_address / bind / listen）
        /// @details 构造与 start() 共用：stop() 关掉监听器后，start() 靠它重新打开
        /// @param[out] ec 失败原因
        /// @return 已打开（或本次打开成功）返回 true
        /// @note 幂等：已经打开时直接返回 true
        bool openHttpAcceptor(boost::system::error_code& ec);

        /// @brief HTTP 监听端点（构造时保存，重启时要用）
        boost::asio::ip::tcp::endpoint epHttp;

        /// @brief 是否信任代理头（X-Forwarded-For / X-Real-IP）来判定客户端 IP
        /// @details 由 setTrustProxy() 设置，默认关闭；创建新会话时传给 HttpSession
        bool trustProxy = false;

        /// @brief      发起一次异步 accept
        /// @details    成功则创建会话、放进会话表并启动读循环；无论成败都会续接下一次 accept
        /// @warning    须在 io_context 运行后调用；acceptor 被关闭导致的取消错误会静默忽略
        /// @note       仅 IO 线程内调用
        void startAccept();

        /// @brief      巡检线程主体
        /// @details    按 httpCheckTime 周期睡眠（可被 stop() 立即唤醒），醒来后 post 到 io_context：
        ///             给空闲超时的会话回 408 并关闭，随后移除已关闭的会话
        /// @warning    在独立线程中运行，禁止直接访问只在 IO 线程内读写的 httpSessions
        /// @note       每轮都通过 selfWeak 取保活指针，取不到说明 HttpServer 已析构，直接退出
        void clearHttpSession();

        /// @brief HTTP 监听器
        boost::asio::ip::tcp::acceptor httpAcceptor;

        /// @brief HTTP 会话集合（仅在 IO 线程内读写）
        std::vector<std::shared_ptr<HttpSession>> httpSessions;

        /// @brief 存储http的回调
        std::shared_ptr<HttpHandleFunction> HHF = nullptr;

        /// @brief 存储 HTTP 会话的空闲超时时间（秒）
        long long httpTimeOut = 0;

        /// @brief 存储巡检线程的轮询时间（秒）
        long long httpCheckTime = 0;

        /// @brief 记录每个 http session的请求体上限（字节，非正数时回退为 10MB）
        int maxHttpSendBufLen = 0;

        /// @brief 记录每个 http session的请求体上限（字节，非正数时回退为 8KB）
        int maxHttpHeaderLen = 1024 * 8;

        /// @brief 记录当前的运行状态
        std::atomic<bool> httpRunning = false;

        /// @brief 用于http巡检线程
        std::thread httpClearSessionThread;

        /// @brief 巡检线程互斥锁
        /// @details 与 queueHttpCV 配合保护 httpRunning 标志，并保证巡检线程的等待可被打断
        /// @note
        std::mutex queueHttpMutex;

        /// @brief 巡检线程条件变量
        /// @details 巡检线程按 httpCheckTime 周期等待；stop() 时 notify_all 立即唤醒它退出
        /// @note
        std::condition_variable queueHttpCV;

        /// @brief httpAcceptor重连错误
        unsigned int httpAcceptorConnectionCount = 0;

        /// @brief 记录忙时的时间，超时自动踢
        long long httpSessionTimeOut = 60;

        /// @brief 最大并发连接数（<=0 表示不限制）
        /// @details 达到上限后新连接会被立刻关闭，避免句柄/内存被吃光
        int maxConnections = 1024;
    };

} // namespace Net::Server::HttpServer
