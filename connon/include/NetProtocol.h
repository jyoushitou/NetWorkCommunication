/// @file        NetProtocol.h
/// @brief       网络通讯连接核心（消息缓存、读写、发送队列）
/// @author      jyoushitou
/// @date        2026-09-16
/// @copyright   Copyright (c) 2026
#pragma once
#include <memory>
#include <string>
#include <deque>
#include <atomic>
#include <cstdint>

#include <boost/asio.hpp>

#include "NetMsgId.h" // 保留消息 ID 的唯一定义处（0 连接测试 / 1 空闲超时 / 2 忙超时；业务从 1000 起）


namespace Net
{
    /// @brief      消息ID长度
    /// @details    消息头部中消息ID所占字节数
    /// @note
    constexpr short HEAD_ID_LENGTH = 8;

    /// @brief      消息长度字段长度
    /// @details    消息头部中「消息长度」字段所占字节数
    /// @note
    constexpr short HEAD_LEN_LENGTH = 4;

    /// @brief      消息头部长度
    /// @details    消息ID长度与消息长度字段长度之和（8 + 4 = 12 字节）
    /// @note       协议头部只有这两个字段，不含请求/目标服务器ID等其它内容
    constexpr short HEAD_LENGTH = HEAD_ID_LENGTH + HEAD_LEN_LENGTH;

    /// @brief      最大消息长度
    /// @details    单条消息允许的最大长度（1M）
    /// @warning    超出该长度视为非法消息
    /// @note
    constexpr int MAX_LENGTH = 1024 * 1024;

    /// @brief      保留消息 ID：连接测试
    /// @details    客户端连接成功后发的那条 "check connection" 用它；
    ///             服务端超时提醒用 Net::Server::ServerTimeoutMsgId(1)/ServerBusyTimeoutMsgId(2)，
    ///             业务消息建议从 1000 起
    /// @note       实际取值来自 NetMsgId.h 的 Net::MsgId::SpecialMsgId::CheckConnection，这里保留旧名字做兼容
    inline constexpr unsigned long long CheckConnectionReturnMsgId =
        static_cast<unsigned long long>(MsgId::SpecialMsgId::CheckConnection);

    /// @brief      无效消息 ID（全 1）
    /// @details    没有 ID 的 RecvNode 用它与真实 ID 区分
    /// @note       用 ~0ULL 而不是 -1ULL，避免 MSVC C4146（对无符号取负）告警
    inline constexpr unsigned long long MSG_ID_INVALID = ~0ULL;

} // namespace Net
