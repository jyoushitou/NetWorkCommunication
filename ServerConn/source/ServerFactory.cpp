/// @file        ServerFactory.cpp
/// @brief       Server 工厂实现
/// @author      jyoushitou
/// @date        2026-12-22
/// @copyright   Copyright (c) 2026

#include "ServerFactory.h"

#include "NetServerIO.h"

#include <utility>

namespace Net
{
    namespace Server
    {
        std::shared_ptr<Server> CreateServer(std::shared_ptr<HandleFunction> callback, unsigned short port,
                                             long long timeOut, long long checkTime, int maxSendBufLen,
                                             long long sessionTimeOut, int maxConnections)
        {
            // 监听端点：0.0.0.0 + 端口号（ep 的构造封装在这里，调用方只传端口号）
            const boost::asio::ip::tcp::endpoint ep(boost::asio::ip::tcp::v4(), port);

            // 其余工作交给「按端点创建」的重载
            return CreateServer(std::move(callback), ep, timeOut, checkTime, maxSendBufLen, sessionTimeOut,
                                maxConnections);
        }

        std::shared_ptr<Server> CreateServer(std::shared_ptr<HandleFunction> callback,
                                             boost::asio::ip::tcp::endpoint ep, long long timeOut, long long checkTime,
                                             int maxSendBufLen, long long sessionTimeOut, int maxConnections)
        {
            // io_context 由 CreateIO() 创建，所有权交给 Server（Server 之后会自己持有）
            auto io = CreateIO();
            return std::make_shared<Server>(std::move(io), ep, std::move(callback), timeOut, checkTime,
                                            maxSendBufLen, sessionTimeOut, maxConnections);
        }
    } // namespace Server
} // namespace Net
