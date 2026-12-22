/// @file        NetServer.h
/// @brief       TCP 服务器与连接会话（Session / Server）
/// @author      jyoushitou
/// @date        2026-09-16
/// @copyright   Copyright (c) 2026

// 防止重复包含
#pragma once
#include <vector>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <memory>
#include <functional>
#include <atomic>
#include <thread>
#include <ctime> // time_t（Session::lastTime）

#include <boost/asio.hpp>

#include "NetConnection.h" // Session 继承自 Connection（Server 只持有 Session，本身不继承 Connection）

/// @namespace  Net
/// @brief      网络通讯模块
/// @details    目前实现了TCP连接
/// @note
#include "NetSession.h"

namespace Net
{
    /// @namespace  Server
    /// @brief      网络通讯服务器子模块
    /// @details    只有TCP连接
    /// @note
    namespace Server
    {
        /// @brief      服务器端
        /// @details    负责 listen / accept 的服务器类：为每个新连接创建 Session，并启动监控线程
        ///             周期巡检（关闭超时会话、回收已关闭会话）；消息不经队列，全部由 HandleFunction 回调交给业务侧
        /// @warning    禁止持有裸指针，必须通过 shared_ptr 管理生命周期
        /// @warning    start() 依赖 shared_from_this()，必须由 shared_ptr 持有后再调用
        class Server : public std::enable_shared_from_this<Server>
        {
        public:
            /// @brief      构造函数
            /// @details    服务器的构造：完成 acceptor 的 open / set_option / bind / listen，并保存各项参数
            /// @param[in] io 服务器的io_context
            /// @param[in] ep 监听的本地端点（地址与端口）
            /// @param[in] HF 业务处理回调（回调内调用 session->reply 回复，库不会自动回包）
            /// @param[in] timeOut 会话空闲超时时间（秒），默认 60 秒
            /// @param[in] checkTime 监控线程检查会话的周期（秒），默认 60 秒
            /// @param[in] maxSendBufLen 每个会话的发送队列允许积压的最大字节数，默认 10MB
            /// @warning    须保证 io 的生命周期长于本服务器；非正数入参会回退为默认值并打印错误日志
            /// @note
            Server(boost::asio::io_context& io, boost::asio::ip::tcp::endpoint ep,
                   std::shared_ptr<HandleFunction> HF = nullptr, long long timeOut = 60, long long checkTime = 60,
                   int maxSendBufLen = 1024 * 1024 * 10, long long sessionTimeOut = 60, int maxConnections = 1024);

            /// @brief      构造函数（持有 io_context 所有权）
            /// @details    参数与上面的构造函数相同，只是 io_context 用 shared_ptr 传入并由本服务器持有：
            ///              调用方只需要保留 Server 对象，io 不会先于服务器析构（CreateServer 用的就是它）
            /// @param[in] io 共享的 io_context；不能为空（否则抛 std::invalid_argument）
            /// @note       其余参数含义同上
            Server(std::shared_ptr<boost::asio::io_context> io, boost::asio::ip::tcp::endpoint ep,
                   std::shared_ptr<HandleFunction> HF = nullptr, long long timeOut = 60, long long checkTime = 60,
                   int maxSendBufLen = 1024 * 1024 * 10, long long sessionTimeOut = 60, int maxConnections = 1024);

            /// @brief      取得服务器使用的 io_context
            /// @return     与服务器共享所有权的 io_context（非拥有构造时是别名）
            /// @note       启动 IO 线程可用 IORunner(server->io())
            std::shared_ptr<boost::asio::io_context> io() const noexcept;

            /// @brief      析构函数
            /// @details    先 stop() 停服并关闭所有会话，再 join 监控线程
            /// @note       派生类析构会自动调用基类析构；join 后可避免 std::thread 析构时 std::terminate
            virtual ~Server();

            /// @brief 启动
            /// @details 置 running、绑定 selfWeak，随后启动监控线程（clearSession）并开始 accept
            /// @warning 会启动一个监控线程；调用者必须已经用 shared_ptr 持有本对象
            /// @note 幂等：已在运行时只打印提示；Stop() 后重启会先回收上一轮的监控线程
            virtual void start();

            /// @brief      停止服务器
            /// @details    置 running=false 并 notify_all 唤醒监控线程，再 post 到 IO 线程关闭 acceptor、逐个关闭会话
            /// @warning    调用后服务器不再接受新连接，须重新构造使用
            /// @note       幂等，可重复调用
            virtual void stop();

        protected:
            /// @brief      所属的 io_context
            /// @details    以 shared_ptr 持有：用「shared_ptr 构造」时拥有它；
            ///              用「io_context& 构造」时是非拥有别名（必须保证调用方让 io 活得更久）
            /// @warning    非拥有构造时，io 的生命周期须长于本服务器
            std::shared_ptr<boost::asio::io_context> ioc;

            /// @brief      自身弱引用
            /// @details    供监控线程与 stop() 安全地判断 Server 是否仍存活，并保活投递到 IO 线程的任务
            /// @note       在 start() 中由 shared_from_this() 赋值
            std::weak_ptr<Server> selfWeak;

            /// @brief      运行状态标志
            /// @details    标识服务器当前是否正在运行；Stop() 置 false 后 accept / 监控线程都会退出
            /// @note       跨线程读写，故使用 std::atomic
            std::atomic<bool> running = false;

            /// @brief      会话列表
            /// @details    管理所有已建立的连接会话
            /// @warning    Session 继承自 enable_shared_from_this，必须用 shared_ptr 管理
            /// @note       仅在 IO 线程内读写
            std::vector<std::shared_ptr<Session>> sessions;

            /// @brief 监听节点
            boost::asio::ip::tcp::endpoint ep;

            /// @brief 关闭监听器与全部会话并清空会话表
            /// @warning 只能在 IO 线程内调用；**例外**：析构阶段 / ioc.stopped() 时
            ///          （那时 IO 线程不跑了，也不会有别的线程动 sessions）
            void closeAll();

            /// @brief 打开Acceptor
            /// @details 为了支持重启的重连
            /// @param[out] ec 错误码
            /// @return 返回连接的状态
            bool openAcceptor(boost::system::error_code& ec);

        private:
            /// @brief      开始接受连接
            /// @details    在 io_context 线程中被调用，异步等待并接受客户端连接，
            ///             为每个新连接创建 Session（关闭 NoDelay）后继续接受下一个连接
            /// @warning    须在 io_context 运行后调用；acceptor 被关闭导致的取消错误会静默忽略
            /// @note       accept 失败时按指数退避重试（上限 5s），服务器已停止则不再重试
            void startAccept();

            /// @brief      监控线程主体
            /// @details    按 checkTime 周期睡眠（可被 stop() 立即唤醒），醒来后 post 到 io_context：
            ///             关闭超时会话，并从 sessions 中移除已关闭的会话
            /// @warning    在独立线程中运行，禁止直接访问只在 IO 线程内读写的 sessions
            /// @note       每轮都通过 selfWeak 取保活指针，取不到说明 Server 已析构，直接退出
            void clearSession();

            /// @brief      监听器
            /// @details    保存用于 listen / accept 的 acceptor
            /// @note       仅在 IO 线程内使用
            boost::asio::ip::tcp::acceptor acceptor;

            /// @brief      监控线程互斥锁
            /// @details    与 queueCV 配合保护 running 标志，并保证监控线程的等待可被打断
            /// @warning    命名沿用历史（原名 queueMutex），已与"消息队列"无关
            /// @note
            std::mutex queueMutex;

            /// @brief      监控线程条件变量
            /// @details    监控线程按 checkTime 周期等待；Stop() 时 notify_all 立即唤醒它退出
            /// @warning    命名沿用历史（原名 queueCV），与"消息到达"无关
            /// @note
            std::condition_variable queueCV;

            /// @brief      失效会话清理线程
            /// @details    定期清理失效会话的后台线程（see clearSession）
            /// @warning    赋值前必须 join 掉上一轮的线程，否则会 std::terminate
            /// @note
            std::thread clearSessionThread;

            /// @brief 回调的函数
            /// @details 整个服务器共用的业务处理回调，创建 Session 时下发给每个会话
            std::shared_ptr<HandleFunction> HF;

            /// @brief 监控线程巡检周期
            /// @details 监控线程每 checkTime 秒巡检一次会话，单位秒（构造函数传入，0 时回退为 60）
            long long checkTime = 60;

            /// @brief 会话空闲超时时间
            /// @details 下发给每个新建 Session 的空闲超时时间，单位秒（构造函数传入，0 时回退为 60）
            long long timeOut = 60;

            /// @brief 记录每个session的最大发送内存
            /// @details 下发给每个新建 Session 的发送队列积压上限，单位字节（非正数时回退为 10MB）
            int maxSendBufLen = 0;

            /// @brief 记录重试次数
            unsigned int acceptorConnectionCount = 0;

            /// @brief 记录会话忙时回包等待时间
            long long sessionTimeOut = 60;

            /// @brief 最大并发连接数（<=0 表示不限制）
            /// @details 达到上限后新连接会被立刻关闭，避免句柄/内存被吃光
            int maxConnections = 1024;
        };

    } // namespace Server
} // namespace Net
