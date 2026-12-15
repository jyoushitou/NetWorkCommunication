/// @file        HttpTypes.h
/// @brief       HTTP 服务端（基于 Boost.Beast，只做报文收发，不含路由）
/// @details     在 TCP 的 Session / Server 之上叠加一层 HTTP 协议处理：
///              解析请求 → 交给业务回调 → 业务通过会话接口回包。
///              路由、鉴权、业务分发一律不做：方法、目标（含 query）、请求体原样交给业务层。
/// @author      jyoushitou
/// @date        2026-09-16
/// @copyright   Copyright (c) 2026
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "NetConnection.h"
#include "NetServer.h"

/// @namespace  HttpServer
/// @brief      HTTP 服务端子模块
/// @details    在 TCP 的 Session / Server 之上叠加一层 HTTP 协议处理
/// @note

namespace Net::Server::HttpServer
{

    /// @brief 响应头列表（名值对，按顺序追加到响应报文）
    /// @details 供业务设置 Set-Cookie / X-Request-Id / X-Cache 这类头；
    ///          与库内已有的头同名时以这里为准（Beast 的 set() 会覆盖同名项）
    /// @note 头名按规范写法书写，值原样输出，不做任何转义
    using ResponseHeaders = std::vector<std::pair<std::string, std::string>>;

    /// @brief 存储一次请求的上下文
    /// @details 名字沿用历史（最早只放 url）；路由删掉之后，这里只保留协议层信息：
    ///          方法、目标、版本、请求体、复用意愿
    /// @warning 每条请求开始时会整体清空，业务层若要异步使用请自行拷贝
    /// @note
    struct Url
    {
        /// @brief 原始请求头（起始行 + 所有头部字段 + 结尾空行，CRLF 分隔；不含消息体）
        /// @details 由 Beast 的解析结果重建，字段顺序与客户端发送顺序一致。
        ///          需要鉴权头 / Cookie / 自定义头时直接在这串里找，或自己按 CRLF 切分。
        /// @note 只有在「请求头读完之后」才有值（body 读取不会改动它）；
        ///       每条请求开始时随 Url 一起清空。
        std::string headers;

        /// @brief 请求方法（"GET" / "POST" / "PUT" / "DELETE" ...）
        std::string method;

        /// @brief 请求目标（如 "/api/user?id=1"，含 query，未做百分号解码）
        std::string target;

        /// @brief HTTP 版本（10 / 11）
        unsigned version = 11;

        /// @brief 请求体（chunked 已由 Beast 解码成明文）
        std::string body;

        /// @brief 客户端是否希望复用连接（HTTP/1.1 默认 true）
        bool keep_alive = true;

        /// @brief 本次请求的请求号（与 httpAsyncReplay 的 seq 参数配对，防止迟到回包串请求）
        unsigned long long seq = 0;

        /// @brief 发起本次请求的客户端 IP（点分十进制，例如 "192.168.1.20"）
        /// @details 默认取 socket 的对端地址（remote_endpoint）；若 HttpServer 打开了
        ///          setTrustProxy(true)，则优先用 X-Forwarded-For（取最左一段）或 X-Real-IP，
        ///          两者都没有时才回退到对端地址
        /// @note 默认 "0.0.0.0"；取不到（连接已断）时保留默认值。
        ///       每条请求开始时随 Url 一起重置，随后由 readHead 重新填入
        std::string requestIP = "0.0.0.0";
    };

    /// @brief HTTP 会话前向声明
    class HttpSession;

    /// @brief 业务回调类型
    /// @details 与前端无关，是通用业务回调
    /// @param[in] session 当前会话（业务层用它回包）
    /// @param[in] url 请求上下文（方法/目标/版本/请求体/复用意愿）
    /// @warning 回调在 IO 线程内执行，禁止长时间阻塞；慢业务请切到工作线程，
    ///          算完后用 session->httpAsyncReplay(body) 回包（该接口线程安全）
    /// @note 返回值为 void，与 TCP 侧的 HandleFunction 保持一致：回包一律走会话接口。
    ///       在回调内直接调用 httpAsyncReplay 也安全——内部是投递到 IO 线程，
    ///       本回调返回后立刻发送；若回调返回时还没回包，会话保持忙状态等着业务层补发
    using HttpHandleFunction = std::function<void(const std::shared_ptr<HttpSession>&, const Url&)>;


} // namespace Net::Server::HttpServer
