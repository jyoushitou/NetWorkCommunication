/// @file        NetServerIO.cpp
/// @brief       TCP 服务端 IO 辅助实现（创建 io_context 与独立 IO 线程）
/// @author      jyoushitou
/// @date        2026-12-22
/// @copyright   Copyright (c) 2026

#include "NetServerIO.h"

#include "Utils.h"

#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

namespace Net
{
    namespace Server
    {
        std::shared_ptr<boost::asio::io_context> CreateIO()
        {
            return std::make_shared<boost::asio::io_context>();
        }

        IORunner::IORunner(std::shared_ptr<boost::asio::io_context> io)
            : io_(std::move(io))
        {
            // io 为空时无法 run：直接抛，避免起一个空线程
            if (!io_)
            {
                throw std::invalid_argument("IORunner: io_context 不能为空");
            }

            running_.store(true);
            thread_ = std::thread(
                [this, io = io_]()
                {
                    try
                    {
                        io->run();
                    }
                    catch (const std::exception& e)
                    {
                        Utils::Out::Release::outErr(std::string("网络线程出现错误：") + e.what());
                    }
                    catch (...)
                    {
                        Utils::Out::Release::outErr("网络线程出现未知错误");
                    }
                    running_.store(false);
                });
        }

        IORunner::~IORunner()
        {
            stop();
            join();
        }

        void IORunner::stop() noexcept
        {
            if (io_)
            {
                io_->stop();
            }
        }

        void IORunner::join() noexcept
        {
            if (thread_.joinable())
            {
                thread_.join();
            }
        }

        bool IORunner::running() const noexcept
        {
            return running_.load();
        }

        std::shared_ptr<boost::asio::io_context> IORunner::io() const noexcept
        {
            return io_;
        }
    } // namespace Server
} // namespace Net
