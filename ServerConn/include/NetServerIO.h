/// @file        NetServerIO.h
/// @brief       TCP 服务端的 IO 辅助：创建 io_context 与独立 IO 线程
/// @author      jyoushitou
/// @date        2026-12-22
/// @copyright   Copyright (c) 2026

#pragma once

#include <atomic>
#include <memory>
#include <thread>

#include <boost/asio.hpp>

namespace Net
{
    namespace Server
    {
        /// @brief      创建一个供服务端使用的 io_context
        /// @details    只负责构造，不启动事件循环；配合 IORunner 在独立线程里 run
        /// @return     由 shared_ptr 管理的 io_context（Server 与 IORunner 共享生命周期）
        /// @note       一个 io_context 只能 run() 一次；需要重启请重新 CreateIO()
        std::shared_ptr<boost::asio::io_context> CreateIO();

        /// @brief      独立 IO 线程
        /// @details    构造时启动线程执行 io->run()，异常被捕获并记录日志；
        ///              stop() 停止事件循环（不阻塞），join() 等待线程退出（幂等）。
        ///              析构时若线程仍 joinable，会先 stop() 再 join()。
        /// @warning     io_context 必须由 CreateIO() 的 shared_ptr 持有；
        ///              本对象应在 Server 停止之后再析构（示例中先 server->stop() 再 ioRunner.join()）
        /// @note        禁止拷贝/移动：一个 io_context 对应一个 IO 线程
        class IORunner
        {
        public:
            /// @brief      构造函数
            /// @param[in]  io io_context（CreateIO() 的返回值，不能为空）
            /// @warning    线程立即启动，调用前 io 中应已有待处理任务（如 Server::start() 已执行），
            ///             否则 run() 会立刻返回
            explicit IORunner(std::shared_ptr<boost::asio::io_context> io);

            /// @brief 析构：停止事件循环并等待 IO 线程结束
            ~IORunner();

            IORunner(const IORunner&) = delete;
            IORunner& operator=(const IORunner&) = delete;
            IORunner(IORunner&&) = delete;
            IORunner& operator=(IORunner&&) = delete;

            /// @brief 停止事件循环（幂等、不阻塞）
            void stop() noexcept;

            /// @brief 等待 IO 线程退出（幂等）
            void join() noexcept;

            /// @brief IO 线程是否在运行
            bool running() const noexcept;

            /// @brief 取得所管理的 io_context
            std::shared_ptr<boost::asio::io_context> io() const noexcept;

        private:
            std::shared_ptr<boost::asio::io_context> io_; ///< 事件循环
            std::thread thread_;                          ///< 独立 IO 线程
            std::atomic<bool> running_{false};            ///< IO 线程是否在运行
        };
    } // namespace Server
} // namespace Net
