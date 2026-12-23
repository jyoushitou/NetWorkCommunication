/// @file        NetServer.cpp
/// @brief       TCP 服务器与连接会话实现（Session / Server）
/// @author      jyoushitou
/// @date        2026-09-16
/// @copyright   Copyright (c) 2026
/// @license     MIT License（详见仓库根目录的 LICENSE 文件）

#include "NetServer.h"

#include "Utils.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <utility>

namespace Net
{
    namespace Server
    {
        namespace
        {
            /// @brief 优雅关闭的宽限期（秒）：超过则强制断开
            /// @details 对端不读数据时 async_write 永远完不成，优雅关闭会一直挂着
            constexpr long long kCloseGraceSeconds = 30;

            /// @brief 校验 io_context 非空并返回引用
            /// @details 供构造函数初始化 acceptor 时使用；为空直接抛，避免解引用空指针
            /// @param[in] io 待校验的 io_context
            /// @return io_context 的引用
            boost::asio::io_context& CheckIO(const std::shared_ptr<boost::asio::io_context>& io)
            {
                if (!io)
                {
                    throw std::invalid_argument("Server: io_context 不能为空");
                }
                return *io;
            }
        } // namespace

        /// @brief      构造函数（不持有 io_context 所有权）
        /// @details    把 io 包装成不删除的 shared_ptr 后委托给持有所有权的构造函数；
        ///             调用方必须保证 io 的生命周期长于本服务器
        /// @param[in] io 服务器的io_context
        /// @param[in] ep 监听的本地端点（地址与端口）
        /// @param[in] HF 业务处理回调（回调内调用 session->reply 回复，库不会自动回包）
        /// @param[in] timeOut 会话空闲超时时间（秒）
        /// @param[in] checkTime 监控线程检查会话的周期（秒）
        /// @param[in] maxSendBufLen 每个会话的发送队列允许积压的最大字节数
        /// @warning    须保证 io 的生命周期长于本服务器；非正数入参会回退为默认值（60 / 60 / 10MB）并打印错误日志
        /// @note
        Server::Server(boost::asio::io_context& io, boost::asio::ip::tcp::endpoint ep,
                       std::shared_ptr<HandleFunction> HF, long long timeOut, long long checkTime, int maxSendBufLen,
                       long long sessionTimeOut, int maxConnections)
            : Server(std::shared_ptr<boost::asio::io_context>(&io, [](boost::asio::io_context*) {}), ep,
                     std::move(HF), timeOut, checkTime, maxSendBufLen, sessionTimeOut, maxConnections)
        {
        }

        /// @brief      构造函数（持有 io_context 所有权）
        /// @details    服务器的构造，完成 acceptor 的 open / set_option / bind / listen，并保存各项参数；
        ///             io_context 由本服务器持有，生命周期不再依赖调用方
        /// @param[in] io 共享的 io_context（不能为空）
        /// @param[in] ep 监听的本地端点（地址与端口）
        /// @param[in] HF 业务处理回调（回调内调用 session->reply 回复，库不会自动回包）
        /// @param[in] timeOut 会话空闲超时时间（秒）
        /// @param[in] checkTime 监控线程检查会话的周期（秒）
        /// @param[in] maxSendBufLen 每个会话的发送队列允许积压的最大字节数
        /// @warning    非正数入参会回退为默认值（60 / 60 / 10MB）并打印错误日志
        /// @note
        Server::Server(std::shared_ptr<boost::asio::io_context> io, boost::asio::ip::tcp::endpoint ep,
                       std::shared_ptr<HandleFunction> HF, long long timeOut, long long checkTime, int maxSendBufLen,
                       long long sessionTimeOut, int maxConnections)
            : ioc(std::move(io)), ep(ep), acceptor(CheckIO(ioc))
        {
            // 给智能指针赋值
            this->HF = HF;

            this->timeOut = (timeOut > 0) ? timeOut : 60;
            this->checkTime = (checkTime > 0) ? checkTime : 60;

            // 判断timeOut、checkTime是否合法
            if (timeOut <= 0 || checkTime <= 0)
            {
                Utils::Out::Release::outWarn("timeOut / checkTime 非法，已回退为默认 60 秒");
            }

            // 初始化每个 session 的发送队列上限（非正数含负数都回退为 10MB）
            if (maxSendBufLen <= 0)
            {
                Utils::Out::Release::outWarn("maxSendBufLen 非法，已回退为默认1024*1024*10");
            }
            this->maxSendBufLen = (maxSendBufLen > 0) ? maxSendBufLen : 1024 * 1024 * 10;

            this->sessionTimeOut = sessionTimeOut;

            // 最大并发连接数（非正数视为不限制）
            this->maxConnections = maxConnections;

            // 将运行状态初始化
            running = false;

            // 初始化连接状态
            acceptorConnectionCount = 0;

            Utils::Out::Release::outMsg("服务器对象初始化完成");
        }

        std::shared_ptr<boost::asio::io_context> Server::io() const noexcept
        {
            return ioc;
        }

        bool Server::openAcceptor(boost::system::error_code& ec)
        {
            if (acceptor.is_open())
            {
                ec.clear();
                return true;
            }

            acceptor.open(ep.protocol(), ec);
            if (ec)
            {
                return false;
            }
            acceptor.set_option(boost::asio::ip::tcp::acceptor::reuse_address(true), ec);
            if (ec)
            {
                return false;
            }
            acceptor.bind(ep, ec);
            if (ec)
            {
                return false;
            }
            acceptor.listen(boost::asio::socket_base::max_listen_connections, ec);
            if (ec)
            {
                return false;
            }
            return true;
        }
        /// @brief      析构函数
        /// @details    先 Stop() 停服并关闭所有会话，再 join 监控线程
        /// @note       派生类析构会自动调用基类析构；join 后可避免 std::thread 析构时 std::terminate
        Server::~Server()
        {
            // 判断session现在连接数，不影响正常析构
            if (!sessions.empty())
            {
                Utils::Out::Release::outErr("Sessions仍有" + std::to_string(sessions.size()) + "个会话未关闭");
            }

            // 先触发停止：置 running=false 并关闭 acceptor / 会话
            stop();

            // 回收清理线程（Stop 已置 running=false，线程会自行退出循环）
            if (clearSessionThread.joinable())
            {
                clearSessionThread.join();
            }
        }

        /// @brief 启动
        /// @details 置 running、绑定 selfWeak（监控线程靠它保活），随后启动监控线程并开始 accept
        /// @warning 会启动一个监控线程；调用者必须已经用 shared_ptr 持有本对象
        /// @note 幂等：已在运行时只打印提示；Stop() 后重启会先 join 掉上一轮的监控线程
        void Server::start()
        {
            // 判断是否已经启动（幂等：已在运行时只打印提示，绝不能去 join 自己那一轮的线程）
            if (running.load())
            {
                Utils::Out::Release::outWarn("服务器已经在运行监听了");
                return;
            }

            // Stop() 后重启：先回收上一轮的监控线程。
            // 给 joinable 的 std::thread 赋值会直接 std::terminate()，在这里兜住。
            if (clearSessionThread.joinable())
            {
                clearSessionThread.join();
            }

            // 尝试连接
            boost::system::error_code ec;
            if (!openAcceptor(ec))
            {
                // ec 现在按引用传出，异常消息里能看到真实原因（如 address in use）
                Utils::Out::Release::outErr("Server 监听失败：" + ec.message());
                throw boost::system::system_error(ec, "Server监听失败");
            }

            // 置运行运行状态
            running = true;

            // 捕获运行时的错误
            try
            {

                // 此处一定安全
                auto self = shared_from_this();
                // 让清理线程有弱引用可用
                selfWeak = self;
                // 创建监控线程
                clearSessionThread = std::thread(&Server::clearSession, this);
                // 启动监听
                startAccept();
            }
            catch (...)
            {
                // 置空
                running.store(false);
                // 唤醒监控线程关闭
                queueCV.notify_all();
                // 等待监控线程结束
                if (clearSessionThread.joinable())
                {
                    clearSessionThread.join();
                }

                // 抛出异常
                throw;
            }
        }

        /// @brief 关闭监听器与全部会话并清空会话表
        /// @warning 只能在 IO 线程内调用；**例外**：析构阶段 / ioc->stopped() 时
        ///          （那时 IO 线程不跑了，也不会有别的线程动 sessions）
        void Server::closeAll()
        {
            // 尝试关闭acceptor
            boost::system::error_code ec;
            acceptor.close(ec);

            // IO 线程不会再执行任何 handler
            const bool ioDead = ioc->stopped();
            // 单独通知每个session
            for (auto& session : sessions)
            {
                if (!session)
                {
                    continue;
                }
                if (ioDead)
                {
                    session->closeHard();
                }
                else
                {
                    session->closeSession();
                }
            }

            // 清空队列
            sessions.clear();
        }

        /// @brief      开始接受连接
        /// @details    在 io_context 线程中被调用，异步等待并接受客户端连接，
        ///             为每个新连接创建对应的 Session（关闭 NoDelay）后继续接受下一个连接
        /// @warning    须在 io_context 运行后调用；acceptor 被关闭导致的取消错误会静默忽略
        /// @note       accept 失败时按指数退避重试（上限 5s），服务器已停止则不再重试
        void Server::startAccept()
        {
            // 保活 Server 自身
            auto self = shared_from_this();

            // 判断运行条件
            if (!running.load())
            {
                return;
            }

            // 创建一个 socket 用于 accept
            auto sock = std::make_shared<boost::asio::ip::tcp::socket>(*ioc);

            // 异步等待并接受新连接
            acceptor.async_accept(
                *sock,
                [this, self, sock](boost::system::error_code ec)
                {
                    // 服务器已停止：acceptor 被主动关闭导致的取消错误（如 system:995）
                    // 是正常退出流程的一部分，不是真正的错误，静默返回即可
                    if (!running)
                        return;

                    if (!ec)
                    {
                        // 连接数上限：达到上限就立刻关掉这条新连接，避免句柄/内存被吃光
                        if (maxConnections > 0 && sessions.size() >= static_cast<std::size_t>(maxConnections))
                        {
                            Utils::Out::Release::outWarn("连接数已达上限 " + std::to_string(maxConnections) + "，拒绝新连接");
                            boost::system::error_code ignored;
                            sock->close(ignored);
                            startAccept();
                            return;
                        }

                        // Session 继承自 enable_shared_from_this，必须用 shared_ptr 管理
                        // 构造函数按值接收 socket，需 std::move(*sock)
                        auto session = std::make_shared<Session>(*ioc, std::move(*sock), HF, timeOut, maxSendBufLen);
                        // 开启 TCP_NODELAY（禁用 Nagle，小包立即发送）
                        session->offNoDelay();
                        // 将session放入sessions里面
                        sessions.push_back(session);
                        // 启动读（继承自 Connection::start()）
                        session->start();

                        this->acceptorConnectionCount = 0;
                        // 继续接受下一个连接
                        startAccept();
                    }
                    else
                    {
                        // 由自身引起的
                        if (ec == boost::asio::error::operation_aborted)
                        {
                            return;
                        }

                        //  监听器已废：重试一万次也不会成功，直接停机
                        if (ec == boost::asio::error::bad_descriptor)
                        {
                            Utils::Out::Release::outErr("监听器已失效，停止 accept：" + ec.message());
                            {
                                std::lock_guard<std::mutex> lock(queueMutex);
                                running.store(false);
                            }
                            // 唤醒监控线程清理所有
                            queueCV.notify_all();
                            return;
                        }
                        // 仅在服务器仍在运行时，才输出真正的 accept 错误
                        Utils::Out::Release::outErr("accept 错误: " + ec.what());

                        if (!running)
                        {
                            return;
                        }

                        acceptorConnectionCount++;

                        const unsigned shift = (std::min)(acceptorConnectionCount, 6u);
                        const long long delayMs = (std::min)(5000LL, 100LL << shift);

                        // 按退避时长重试（100ms → 200ms → … 上限 5s）
                        auto timer = std::make_shared<boost::asio::steady_timer>(*ioc, std::chrono::milliseconds(delayMs));
                        timer->async_wait(
                            [this, self, timer](const boost::system::error_code& waitEC)
                            {
                                if (!waitEC || running)
                                {
                                    startAccept();
                                }
                                else
                                {
                                    return;
                                }
                            });
                    }
                });
        }

        /// @brief      监控线程主体
        /// @details    按 checkTime 周期睡眠（可被 Stop() 立即唤醒），醒来后 post 到 io_context：
        ///             对超时会话发送提示并关闭，随后移除已关闭的会话
        /// @warning    在独立线程中运行，禁止直接访问只在 IO 线程内读写的 sessions
        /// @note       每轮都通过 selfWeak 取保活指针，取不到说明 Server 已析构，直接退出
        void Server::clearSession()
        {
            // 服务器运行期间循环巡检（running=false 后退出循环）
            while (running.load())
            {
                {
                    // 创建锁变量
                    std::unique_lock<std::mutex> lock(queueMutex);

                    // 拿到锁后再确认一次运行状态
                    if (!running.load())
                    {
                        break;
                    }

                    // 先在锁内等一轮；被 Stop() 唤醒时立即退出，不必等满周期
                    queueCV.wait_for(lock, std::chrono::seconds(checkTime), [this]() { return !running.load(); });
                    if (!running.load())
                    {
                        break;
                    }
                }

                // 获取其保活指针
                auto self = selfWeak.lock();
                if (!self)
                {
                    return;
                }
                // post 到 io_context，在 IO 线程内清理失效会话（避免跨线程直接改 sessions）
                boost::asio::post(*ioc,
                                  [this, self]()
                                  {
                                      // 逐个会话检查
                                      for (auto& it : sessions)
                                      { // 判断是否超时
                                          if (it->timeOut() && !it->isClosed())
                                          {
                                              if (it->busing())
                                              {
                                                  if (it->busyTimedOut(sessionTimeOut))
                                                  {
                                                      Utils::Out::Release::outWarn("回包时间过长");
                                                      // 发不发得出去都要关：原来只在发送成功时才关，失败会让这条连接永久占着
                                                      it->reply(ServerBusyTimeoutMsgId, "bussing timeout");
                                                      it->closeSession();
                                                  }
                                                  continue;
                                              }

                                              try
                                              {
                                                  // 回复提醒消息
                                                  it->reply(ServerTimeoutMsgId, "长时间未发送，关闭连接");
                                              }
                                              catch (const std::exception& e)
                                              {
                                                  Utils::Out::Release::outErr("发送关闭消息出现了错误" + std::string(e.what()));
                                              }
                                              catch (...)
                                              {
                                                  Utils::Out::Release::outErr("未知错误");
                                              }
                                              // 关闭
                                              it->closeSession();
                                          }
                                      }

                                      // 第三轮：优雅关闭宽限期兜底（对端不读时发送队列永远发不完）
                                      for (auto& it : sessions)
                                      {
                                          if (it && it->needForceClose(kCloseGraceSeconds))
                                          {
                                              try
                                              {
                                                  it->forceClose();
                                              }
                                              catch (...)
                                              {
                                                  Utils::Out::Release::outErr("强制关闭会话时出现未知错误");
                                              }
                                          }
                                      }

                                      // 检查是否关闭（socket 真正关闭才回收）
                                      for (auto it = sessions.begin(); it != sessions.end();)
                                      {
                                          if ((*it)->needReclaim())
                                          {
                                              // 避免悬空的迭代器
                                              it = sessions.erase(it);
                                              // 避免后面自增
                                              continue;
                                          }
                                          ++it;
                                      }
                                  });
            }
        }

        /// @brief      停止服务器
        /// @details    置 running=false 并 notify_all 唤醒监控线程，再 post 到 IO 线程关闭 acceptor、逐个关闭会话
        /// @warning    调用后服务器不再接受新连接，须重新构造使用
        /// @note       幂等，可重复调用；Server 尚未 start()（selfWeak 为空）时只置标志
        void Server::stop()
        {
            {
                // 加锁
                std::lock_guard<std::mutex> lock(queueMutex);

                // 无条件置停止标志（幂等；这里绝不做任何"闸门"早退，否则关闭动作会被跳过）
                running = false;
            }

            // 唤醒正在周期等待的监控线程，让它立即退出等待
            queueCV.notify_all();

            // 保活，不保存引用
            auto self = selfWeak.lock();

            // 从未 start() / 正在析构 / IO 线程已停：投递出去也没人执行 → 就地同步关闭
            if (self == nullptr || ioc->stopped())
            {
                closeAll();
                return;
            }

            // post 到 IO 线程执行关闭动作（复用 closeAll，避免两份关闭逻辑漂移）
            boost::asio::post(*ioc, [this, self]() { closeAll(); });
        }

    } // namespace Server
} // namespace Net
