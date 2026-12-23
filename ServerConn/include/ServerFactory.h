/// @file        ServerFactory.h
/// @brief       Server 工厂：传入业务回调，返回创建好的服务器对象
/// @author      jyoushitou
/// @date        2026-12-22
/// @copyright   Copyright (c) 2026

#pragma once

#include "NetServer.h" // Server / HandleFunction

#include <memory>

#include <boost/asio.hpp>

namespace Net
{
    namespace Server
    {
        /// @brief 默认监听端口（CreateServer 不传端点时使用）
        inline constexpr unsigned short kDefaultListenPort = 26990;

        /// @brief      创建服务器对象：传入业务回调与端口号，返回创建好的 Server
        /// @details    内部调用 CreateIO() 创建 io_context 并把所有权交给 Server（可用 server->io() 取回），
        ///             同时按端口号构造监听端点 0.0.0.0:port（ep 的构造封装在这里，调用方只传端口号）；
        ///             其余参数与 Server 构造一致。创建后请调用 start() 开始监听，
        ///             IO 线程可用 IORunner(server->io()) 启动。
        /// @param[in]  callback 业务回调（可为空；为空时收到消息即关闭会话）
        /// @param[in]  port     监听端口（默认 kDefaultListenPort = 26990），绑定在 0.0.0.0 上
        /// @param[in]  timeOut  会话空闲超时（秒），默认 60
        /// @param[in]  checkTime 监控线程巡检周期（秒），默认 60
        /// @param[in]  maxSendBufLen 单会话发送队列上限（字节），默认 10MB
        /// @param[in]  sessionTimeOut 忙超时（秒），默认 60
        /// @param[in]  maxConnections 最大并发连接数，默认 1024（<=0 表示不限制）
        /// @return     创建好的服务器对象（只有它，io_context 由 Server 持有）
        /// @note       等价于 make_shared<Server>(CreateIO(), endpoint(0.0.0.0, port), callback, ...)
        std::shared_ptr<Server> CreateServer(
            std::shared_ptr<HandleFunction> callback = nullptr, unsigned short port = kDefaultListenPort,
            long long timeOut = 60, long long checkTime = 60, int maxSendBufLen = 1024 * 1024 * 10,
            long long sessionTimeOut = 60, int maxConnections = 1024);

        /// @brief      创建服务器对象：传入业务回调与监听端点，返回创建好的 Server
        /// @details    与端口号版本等价，只是监听端点由调用方给出（可以指定监听地址，
        ///             例如只监听 127.0.0.1，或使用 IPv6 地址）。
        ///             内部调用 CreateIO() 创建 io_context，并把所有权交给 Server（可用 server->io() 取回）；
        ///             其余参数与 Server 构造一致。创建后请调用 start() 开始监听，
        ///             IO 线程可用 IORunner(server->io()) 启动。
        /// @param[in]  callback 业务回调（可为空；为空时收到消息即关闭会话）
        /// @param[in]  ep       监听端点（地址 + 端口，原样交给 Server）
        /// @param[in]  timeOut  会话空闲超时（秒），默认 60
        /// @param[in]  checkTime 监控线程巡检周期（秒），默认 60
        /// @param[in]  maxSendBufLen 单会话发送队列上限（字节），默认 10MB
        /// @param[in]  sessionTimeOut 忙超时（秒），默认 60
        /// @param[in]  maxConnections 最大并发连接数，默认 1024（<=0 表示不限制）
        /// @return     创建好的服务器对象（只有它，io_context 由 Server 持有）
        /// @note       等价于 make_shared<Server>(CreateIO(), ep, callback, ...)
        std::shared_ptr<Server> CreateServer(
            std::shared_ptr<HandleFunction> callback, boost::asio::ip::tcp::endpoint ep, long long timeOut = 60,
            long long checkTime = 60, int maxSendBufLen = 1024 * 1024 * 10, long long sessionTimeOut = 60,
            int maxConnections = 1024);
    } // namespace Server
} // namespace Net
