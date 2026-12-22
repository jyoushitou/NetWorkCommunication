/// @file        ServerHandler.cpp
/// @brief       服务端示例的业务回调实现
/// @author      jyoushitou
/// @date        2026-12-22
/// @copyright   Copyright (c) 2026

#include "ServerHandler.h"

#include "Utils.h"

void HandleMessage(const std::shared_ptr<Net::Server::Session>& session, const unsigned long long& msg_id,
                   const std::string& msg)
{
    Utils::Out::Release::outMsg("收到客户端消息: " + msg);

    // TODO: 在这里编写你的业务处理逻辑

    // 用收到的同一 msg_id 回复，便于客户端追踪链路（库不会自动回包）
    session->reply(msg_id, "服务器已经收到消息");
}
