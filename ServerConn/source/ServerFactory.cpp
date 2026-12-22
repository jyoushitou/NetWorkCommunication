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
