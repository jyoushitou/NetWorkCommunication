/// @file        NetSession.h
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
#include "ReturnCode.h"    // Utils::ReturnCode：reply 的返回值（Success / InvalidParam）

/// @namespace  Net
/// @brief      网络通讯模块
/// @details    目前实现了TCP连接
/// @note

namespace Net
{
    /// @namespace  Server
    /// @brief      网络通讯服务器子模块
    /// @details    只有TCP连接
    /// @note
    namespace Server
    {
        /// @brief      会话退出关键字（默认值）
        /// @details    Session 收到内容等于该字符串的消息时，直接关闭本次会话（不再进入业务回调）
        /// @note       这里是默认值 "EXIT"（编译期常量）；运行期可用 SetCloseCommand() 自定义
        inline constexpr const char* CloseCommand = "EXIT";

        /// @brief      设置会话退出关键字（自定义魔法字）
        /// @details    运行期修改：之后 Session::recvToWork 收到内容等于新关键字的消息就直接关闭会话；
        ///              不调用时默认就是 CloseCommand（"EXIT"）。
        /// @param[in]  command 新的退出关键字（不能为空）
        /// @return     设置成功返回 Utils::ReturnCode::Success；command 为空返回 InvalidParam（原值保持不变）
        /// @warning    全局生效（所有 Session 共用），建议在 start() 之前设置；内部加锁，线程安全
        /// @note       常量 CloseCommand 是默认值；本函数改的是运行期当前值
        Utils::ReturnCode SetCloseCommand(std::string command);

        /// @brief      取得当前会话退出关键字
        /// @return     当前生效的退出关键字副本（默认 "EXIT"）
        /// @note       线程安全
        std::string GetCloseCommand();

        /// @brief 服务端主动通知的保留消息 ID
        /// @details 与客户端连接测试（Net::CheckConnectionReturnMsgId = 3）区分开：
        ///          0 = 退出，1 = 空闲超时提醒，2 = 忙超时提醒；业务消息建议从 1000 起
        /// @note 实际取值来自 NetMsgId.h 的 Net::MsgId::SpecialMsgId::ServerTimeout，这里保留旧名字做兼容
        inline constexpr unsigned long long ServerTimeoutMsgId =
            static_cast<unsigned long long>(MsgId::SpecialMsgId::ServerTimeout);

        /// @brief 服务端忙超时提醒的保留消息 ID
        /// @note  实际取值来自 NetMsgId.h 的 Net::MsgId::SpecialMsgId::ServerBusyTimeout
        inline constexpr unsigned long long ServerBusyTimeoutMsgId =
            static_cast<unsigned long long>(MsgId::SpecialMsgId::ServerBusyTimeout);

        /// @brief 连接会话前向声明
        class Session;

        /// @brief 消息回调类型
        /// @details 收到消息后由该回调处理；回调无返回值，回复需在回调内主动调用 session->reply(msg_id, msg)
        /// @warning 禁止持有session裸指针，必须使用shared_ptr延长生命周期；回调内部禁止长时间阻塞
        /// @note 回调在 IO 线程内执行
        using HandleFunction = std::function<void(const std::shared_ptr<Session>& session,
                                                  const unsigned long long& msg_id, const std::string& msg)>;

        /// @brief      连接会话
        /// @details    tcp通讯的会话，负责与单个客户端收发数据
        /// @warning    禁止持有裸指针，必须通过 shared_ptr 管理生命周期
        /// @warning    同一个 io_context 只允许由一个线程 run()，会话的所有状态都按单线程 IO 设计
        class Session : public Connection
        {
        public:
            /// @brief      构造函数
            /// @details    session的构造：接管 socket，保存业务回调、超时时间与发送上限，并初始化活动时间
            /// @param[in] io 连接的io_context
            /// @param[in] sock 连接的socket（按值传入，内部 move 给基类）
            /// @param[in] HF 消息回调函数（可为空，为空时收到消息即关闭会话）
            /// @param[in] timeout 空闲超时时间（秒）
            /// @param[in] maxSendBufLen 发送队列允许积压的最大字节数
            /// @note       timeout 传 0 时回退为默认 60 秒
            Session(boost::asio::io_context& io, boost::asio::ip::tcp::socket sock, std::shared_ptr<HandleFunction> HF,
                    long long timeout, int maxSendBufLen);

            ~Session() override = default;

            /// @brief      回复消息
            /// @details    线程安全的发送入口（内部 post 到 IO 线程），向该客户端回复一条消息
            /// @param[in] msg_id 消息全局唯一ID
            /// @param[in] msg 消息序列化字符串
            /// @warning    禁止在回调或事件循环中长时间阻塞；msg 为空或超过 MAX_LENGTH 时返回 InvalidParam
            /// @return     投递成功返回 Utils::ReturnCode::Success；消息为空或超长返回 InvalidParam
            /// @note       返回非 Success 表示未受理（空消息 / 超长），调用方可据此记日志
            Utils::ReturnCode reply(unsigned long long msg_id, const std::string& msg);

            /// @brief      关闭函数
            /// @details    置位停止标志并走基类的优雅关闭（先把发送队列发完再断开）
            /// @warning    线程安全，最终关闭在 IO 线程内完成
            /// @note
            virtual void closeSession();

            /// @brief      是否已关闭
            /// @details    判断连接是否已进入关闭流程（stop / closing）或 socket 已断开
            /// @return     已关闭返回 true，否则返回 false
            /// @warning    仅在 IO 线程内调用，避免跨线程读取非原子状态
            /// @note
            bool isClosed();

            /// @brief      判断是否超时
            /// @details    以最后一次活动时间 lastTime 为基准，与 timeout 比较
            /// @return     true超时，false未超时
            /// @note       由巡检线程 post 到 IO 线程后调用
            bool timeOut();

            /// @brief 同步硬关闭（不清队列、不等待）
            /// @warning **只在 IO 线程已停止时使用**（析构阶段 / ioc.stopped()）
            /// @note 内部走基类 errToClose()，幂等
            void closeHard();

            /// @brief  是否在忙（正在处理请求，含等待业务异步回包、响应写出中）
            /// @return 忙返回 true
            /// @note   供空闲巡检判断，避免误杀正在等业务回包的会话
            bool busing() const;

            /// @brief 忙状态是否已超过上限（仅在 IO 线程调用）
            /// @param limitSec 当前时间
            /// @return
            bool busyTimedOut(long long limitSec) const;

            /// @brief 是否超过优雅关闭宽限期
            /// @details 已请求关闭、但 socket 还没关（对端不读数据时 async_write 永远完不成）
            /// @warning 仅在 IO 线程内调用
            /// @note
            bool needForceClose(long long graceSec);

            /// @brief 强制关闭（不等发送队列，直接断开）
            /// @warning 仅在 IO 线程内调用
            /// @note
            void forceClose();

            /// @brief 是否可以从会话表回收（socket 已真正关闭）
            /// @warning 仅在 IO 线程内调用
            /// @note 与 isClosed() 的区别：isClosed() 在"刚请求关闭"时就为真
            bool needReclaim()
            {
                return !socket.is_open();
            }

        protected:
            /// @brief      业务处理
            /// @details    收到消息后的具体业务实现，由基类回调触发：内容等于当前退出关键字
            ///             （默认 CloseCommand = "EXIT"，可由 SetCloseCommand() 修改）时关闭会话，
            ///             否则转交 HF 处理（HF 为空时也关闭会话）
            /// @param[in] msg_id 消息全局唯一ID
            /// @param[in] msg 消息序列化字符串
            /// @warning    禁止在回调内部长时间阻塞，会阻塞asio事件循环
            /// @note
            void recvToWork(const unsigned long long msg_id, std::string msg);

            /// @brief      更新连接时间
            /// @details    刷新 lastTime，供超时巡检使用，避免空闲连接长期占线
            /// @note       重写基类虚函数；在每次读写操作后由基类调用，也可手动调用
            void updateTime() override;

            /// @brief 重写关闭最后的流程
            /// @details 用于在session最后关闭时销毁其他动态数据
            /// @warning 当前是空实现：Session 没有需要额外释放的动态资源
            /// @note 由基类 socketClose() 保证只回调一次
            void derivedToClose() override;

            /// @brief 是否正在处理请求（避免巡检线程误杀正在等待业务返回的会话）
            std::atomic<bool> busy = false;

            /// @brief 进入忙状态的时刻（秒），供 busyTimedOut() 计算忙了多久
            /// @details 采用原子时间戳，0 表示不在忙
            /// @note 派生类（如 HttpSession）需要在置忙/复位时一并维护它
            std::atomic<time_t> busySince = 0;

        private:
            // 将tosend函数降级为保护
            // 发送消息使用reply
            using Connection::toSend;

            /// @brief      获取自身的指针
            /// @details    把 shared_from_this() 向下转型为 Session 的 shared_ptr，供回调向外传递
            /// @return     Session 的 shared_ptr（static_pointer_cast 不做运行时校验，正常不会为空）
            /// @warning    仅在对象由 shared_ptr 持有时可用，否则 shared_from_this() 抛出 std::bad_weak_ptr
            std::shared_ptr<Session> getSession();

            /// @brief 回调函数
            /// @details 用于收到消息的具体消息处理（在 IO 线程内调用）
            std::shared_ptr<HandleFunction> HF = nullptr;

            /// @brief 记录超时时间
            /// @details 会话空闲超时时间，单位秒（构造函数传入，0 时回退为 60）
            long long timeout = 60;

            /// @brief 最后更新时间
            /// @details 记录最后一次读写活动的时间戳（秒），timeOut() 依据它判断空闲超时
            /// @note
            std::atomic<time_t> lastTime{0};

            /// @brief 停止标志
            /// @details 标识该会话是否已被请求关闭（由 closeSession 置位）
            /// @note
            std::atomic<bool> stop = false;

            /// @brief 请求关闭的时刻（秒），0 表示未请求关闭
            /// @details 供 needForceClose() 计算优雅关闭已经等了多久
            /// @note
            std::atomic<time_t> closeReqTime{0};
        };


    } // namespace Server
} // namespace Net
