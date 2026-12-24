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
#include <thread>
#include <utility>

namespace Net
{
    namespace Server
    {
        namespace
        {
            /// @brief 当前会话退出关键字的互斥锁
            std::mutex gCloseCommandMutex;

            /// @brief 当前会话退出关键字（默认 EXIT；SetCloseCommand 可改）
            std::string gCloseCommand = CloseCommand;
        } // namespace

        Utils::ReturnCode SetCloseCommand(std::string command)
        {
            // 空关键字会让「空消息」也触发退出，直接拒绝
            if (command.empty())
            {
                return Utils::ReturnCode::InvalidParam;
            }

            std::lock_guard<std::mutex> lock(gCloseCommandMutex);
            gCloseCommand = std::move(command);
            return Utils::ReturnCode::Success;
        }

        std::string GetCloseCommand()
        {
            std::lock_guard<std::mutex> lock(gCloseCommandMutex);
            return gCloseCommand;
        }

        /// @brief      构造函数
        /// @details    session的构造：接管 socket，保存业务回调、超时时间与发送上限，并初始化活动时间
        /// @param[in] io 连接的io_context
        /// @param[in] sock 连接的socket（按值传入，内部 move 给基类）
        /// @param[in] HF 消息回调函数（可为空，为空时收到消息即关闭会话）
        /// @param[in] timeout 空闲超时时间（秒）
        /// @param[in] maxSendBufLen 发送队列允许积压的最大字节数
        /// @note       timeout 传 0 时回退为默认 60 秒
        Session::Session(boost::asio::io_context& io, boost::asio::ip::tcp::socket sock,
                         std::shared_ptr<HandleFunction> HF, long long timeout, int maxSendBufLen)
            : Connection(std::move(sock), io, maxSendBufLen)
        {
            // 初始化停止状态置为false
            stop = false;
            // 给回调函数赋值
            this->HF = HF;
            // 非正数（含负数）回退为默认 60 秒：负数会让 timeOut() 恒为真，会话一进巡检就被秒关
            if (timeout <= 0)
            {
                Utils::Out::Release::outWarn("timeout 非法（" + std::to_string(timeout) + "），已回退为默认 60 秒");
            }
            this->timeout = (timeout > 0) ? timeout : 60;

            // 初始化时间
            updateTime();
        }

        /// @brief      业务处理
        /// @details    收到消息后的具体业务实现，由基类回调触发：输出消息、调用回调函数并把响应回复给客户端；
        ///             消息内容等于当前退出关键字（默认 CloseCommand，可由 SetCloseCommand 修改）时直接关闭会话
        /// @param[in] msg_id 消息全局唯一ID
        /// @param[in] msg 消息序列化字符串
        /// @warning    禁止在回调内部长时间阻塞，会阻塞asio事件循环
        /// @note       未设置回调函数（HF 为空）时也会关闭会话
        void Session::recvToWork(const unsigned long long msg_id, std::string msg)
        {
            // 只提示"收到了多大的一条消息"，不打消息体：
            // 业务口是 protobuf 二进制，直接往控制台打会刷屏，还会把终端编码搞乱
            Utils::Out::Debug::outDebug("收到客户端消息，id=" + std::to_string(msg_id) + "，长度 " + std::to_string(msg.size()) + " 字节");

            // 获得自身指针
            auto self = getSession();

            // 约定：msg_id == Net::MsgId::SpecialMsgId::Exit(0) 即退出，直接关会话，不进入业务回调
            if (msg_id == static_cast<unsigned long long>(Net::MsgId::SpecialMsgId::Exit))
            {
                Utils::Out::Debug::outDebug("收到退出 ID(0)，关闭会话");
                closeSession();
                return;
            }

            if (msg == GetCloseCommand())
            {
                // 收到退出信号
                // 关闭这次会话，最后析构交给Server的监控线程
                closeSession();
                return;
            }

            // 判断是否获得了回调函数指针
            if (HF != nullptr)
            {
                // HF必须要可以有回复消息
                (*HF)(self, msg_id, msg);
                return;
            }
            else
            {
                Utils::Out::Release::outErr("未设置消息回调函数！");

                closeSession();
                return;
            }
        }

        /// @brief      获取自身的指针
        /// @details    把 shared_from_this() 向下转型为 Session 的 shared_ptr（static_pointer_cast）
        /// @return     Session 的 shared_ptr（static_pointer_cast 不做运行时校验，正常不会为空）
        /// @warning    仅在对象由 shared_ptr 持有时可用，否则 shared_from_this() 抛出 std::bad_weak_ptr
        std::shared_ptr<Session> Session::getSession()
        {
            return std::static_pointer_cast<Session>(shared_from_this());
        }

        /// @brief      回复消息
        /// @details    线程安全的发送入口（内部 post 到 IO 线程），向该客户端回复一条消息
        /// @param[in] msg_id 消息全局唯一ID
        /// @param[in] msg 消息序列化字符串
        /// @return     投递成功返回 Utils::ReturnCode::Success；消息为空或超长返回 InvalidParam
        /// @warning    禁止在回调或事件循环中长时间阻塞；msg 为空或超过 MAX_LENGTH 时只打印日志并返回 InvalidParam
        /// @note
        Utils::ReturnCode Session::reply(unsigned long long msg_id, const std::string& msg)
        {
            if (msg.empty())
            {
                Utils::Out::Release::outWarn("消息为空或者消息id错误");
                return Utils::ReturnCode::InvalidParam;
            }

            if (msg.size() > static_cast<std::size_t>(MAX_LENGTH))
            {
                Utils::Out::Release::outWarn("消息过长（" + std::to_string(msg.size()) + " > " + std::to_string(MAX_LENGTH) +
                                   "），已丢弃");
                return Utils::ReturnCode::InvalidParam;
            }

            Utils::Out::Debug::outDebug("正在发送回复数据");

            // 发送数据（由 toSend 给出最终结果）
            return toSend(msg_id, msg);
        }

        /// @brief      关闭函数
        /// @details    置位停止标志 stop，并调用基类的优雅关闭（先把发送队列发完再断开）
        /// @warning    线程安全，实际关闭动作在 IO 线程内完成
        /// @note       对象析构由 Server 的监控线程在回收 sessions 时完成
        void Session::closeSession()
        {
            stop = true;
            // 记下请求关闭的时刻，供 needForceClose() 计算优雅关闭已经等了多久
            closeReqTime.store(Utils::Time::nowTime());
            // 使用基类的关闭函数
            stopToClose();
        }

        /// @brief 同步硬关闭（不清队列、不等待）
        /// @warning **只在 IO 线程已停止时使用**（析构阶段 / ioc.stopped()）
        /// @note 内部走基类 errToClose()，幂等
        void Session::closeHard()
        {
            stop.store(true);
            // 错误的关闭
            errToClose();
        }

        /// @brief 重写关闭最后的流程
        /// @details 用于在session最后关闭时销毁其他动态数据
        /// @warning 当前是空实现：Session 没有需要额外释放的动态资源
        /// @note 由基类 socketClose() 保证只回调一次
        void Session::derivedToClose()
        {
        }

        /// @brief      更新连接时间
        /// @details    刷新 lastTime，供超时巡检使用，避免空闲连接长期占线
        /// @note       重写基类虚函数；每次读写操作后由基类调用，也可手动调用
        void Session::updateTime()
        {
            // 更新成员变量 lastTime（不能写成局部变量，否则只是遮蔽，等于没更新）
            lastTime = Utils::Time::nowTime();
        }

        /// @brief      判断是否超时
        /// @details    以最后一次活动时间 lastTime 为基准，与 timeout 比较
        /// @return     true超时，false未超时
        /// @note       由监控线程在 IO 线程内调用
        bool Session::timeOut()
        {
            return timeout < Utils::Time::computeTime(lastTime);
        }

        /// @brief      是否已关闭
        /// @details    判断连接是否已进入关闭流程或 socket 已断开
        /// @return     已关闭返回 true，否则返回 false
        /// @warning    仅在 IO 线程内调用，避免跨线程读取非原子状态
        /// @note
        bool Session::isClosed()
        {
            // 仅在 IO 线程内调用（socket.is_open() 非线程安全）
            return stop.load() || closing.load() || !socket.is_open();
        }

        /// @brief 是否超过优雅关闭宽限期
        /// @details 已请求关闭、但 socket 还没关，且距请求关闭已超过 graceSec 秒
        /// @warning 仅在 IO 线程内调用
        /// @note
        bool Session::needForceClose(long long graceSec)
        {
            if (!stop.load() || !socket.is_open())
            {
                return false;
            }

            const time_t req = closeReqTime.load();
            return req != 0 && Utils::Time::computeTime(req) > graceSec;
        }

        /// @brief 强制关闭（不等发送队列）
        /// @warning 仅在 IO 线程内调用
        /// @note
        void Session::forceClose()
        {
            Utils::Out::Release::outWarn("会话优雅关闭超过宽限期，强制断开");
            errToClose();
        }

        /// @brief  是否在忙（正在处理请求，含等待业务异步回包）
        /// @return 忙返回 true
        /// @note   供空闲巡检判断，避免误杀正在等业务回包的会话
        bool Session::busing() const
        {
            return busy.load(std::memory_order_relaxed);
        }

        /// @brief 忙状态是否已超过上限（仅在 IO 线程调用）
        /// @param limitSec 当前时间
        /// @return
        bool Session::busyTimedOut(long long limitSec) const
        {
            // 判断是否在非忙时候
            if (!busy.load(std::memory_order_relaxed))
            {
                return false;
            }
            // 判断是否超时
            return busySince != 0 && Utils::Time::computeTime(busySince) > limitSec;
        }

        //===Server===

    } // namespace Server
} // namespace Net
