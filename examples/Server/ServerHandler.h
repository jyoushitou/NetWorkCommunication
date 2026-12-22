/// @file        ServerHandler.h
/// @brief       服务端示例的业务回调（收到客户端消息后的处理逻辑）
/// @author      jyoushitou
/// @date        2026-12-22
/// @copyright   Copyright (c) 2026

#pragma once

#include "NetSession.h" // Session / HandleFunction

#include <memory>
#include <string>

/// @brief      业务回调：收到客户端消息后回复确认
/// @details    在 IO 线程中执行，无返回值；回复需在回调内调用 session->reply()
/// @param[in]  session 当前会话（回复通过它发出）
/// @param[in]  msg_id  消息 ID（回复时原样带回，便于客户端追踪链路）
/// @param[in]  msg     消息内容
/// @warning    禁止在回调内长时间阻塞，会阻塞整个 IO 线程
/// @note       签名与 Net::Server::HandleFunction 一致，可直接传给 Server 构造函数
void HandleMessage(const std::shared_ptr<Net::Server::Session>& session, const unsigned long long& msg_id,
                   const std::string& msg);
