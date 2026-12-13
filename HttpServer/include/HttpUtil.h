/// @file        HttpUtil.h
/// @brief       HTTP 层内部辅助（不对外安装，只给 HttpSession.cpp / HttpServer.cpp 用）
/// @details     原来是 NetHttpServer.cpp 里的匿名命名空间；两个类都要用，
///              提成 inline 定义放进头文件，既保持每个 TU 一份的语义，也不必新增 .cpp。
#pragma once

#include <string>

namespace Net::Server::HttpServer
{
            /// @brief 构造一个最小的 JSON 错误体
            /// @param[in] msg 错误描述
            /// @return 形如 {"code":1,"msg":"..."} 的字符串
            /// @note  错误体统一用 JSON，方便前端直接解析；空 body 现在是合法响应，
            ///        但错误场景仍建议给一段可读的 JSON，别让调用方对着空串猜
    inline std::string ErrorBody(const char* msg)
            {
                return std::string("{\"code\":1,\"msg\":\"") + msg + "\"}";
            }

            /// @brief 传给基类的"发送队列上限"
            /// @details HTTP 链路不走基类的二进制发送队列（toSend），这个值只是为满足基类构造；
            ///          不要再把 HTTP 的报文上限传进来，两个语义完全不同
    inline constexpr int kBaseSendQueueUnused = 1024 * 1024 * 10;

            /// @brief      把 Beast 解析出的请求头还原成原始文本
            /// @details    输出与客户端发出的头部块一致：起始行 + 逐字段 name: value + 结尾空行，
            ///             全部用 CRLF 分隔，不含消息体；字段顺序沿用客户端发送顺序。
            /// @param[in] req Beast 解析得到的 request（模板化以适配不同 body 类型）
            /// @return     形如 "GET /api/user?id=1 HTTP/1.1\r\nHost: x\r\n\r\n"
            /// @note        字段名取自 name_string()：已知字段是 Beast 的规范拼写，未知字段保留原样
            template <class Request>
            std::string BuildRawHeaders(const Request& req)
            {
                std::string out;
                out.reserve(256); // 常见请求头在几百字节内，预留一次即可

                // 起始行：<method> <target> HTTP/<major>.<minor>
                const auto methodView = req.method_string();
                const auto targetView = req.target();
                out.append(methodView.data(), methodView.size());
                out.push_back(' ');
                out.append(targetView.data(), targetView.size());
                out.append(" HTTP/");
                out.push_back(static_cast<char>('0' + (req.version() / 10) % 10)); // 11 -> '1'
                out.push_back('.');
                out.push_back(static_cast<char>('0' + req.version() % 10)); // 11 -> '1'
                out.append("\r\n");

                // 头部字段：逐条拼接，保持客户端发送顺序
                for (const auto& field : req.base())
                {
                    const auto name = field.name_string();
                    const auto value = field.value();
                    out.append(name.data(), name.size()); // 字段名
                    out.append(": ");                     // 冒号 + 一个空格，与抓包看到的一致
                    out.append(value.data(), value.size()); // 字段值（原样，不做解码）
                    out.append("\r\n");
                }

                // 头部结束的空行：区分「头结束」与「体开始」
                out.append("\r\n");
                return out;
            }

            /// @brief 去掉首尾空白（空格 / 制表符 / CR / LF）
    inline std::string TrimCopy(const std::string& s)
            {
                const auto first = s.find_first_not_of(" \t\r\n");
                if (first == std::string::npos)
                {
                    return {};
                }
                const auto last = s.find_last_not_of(" \t\r\n");
                return s.substr(first, last - first + 1);
            }

            /// @brief      决定本次请求的客户端 IP
            /// @details    trustProxy=false 时直接用 socket 对端地址；true 时依次尝试
            ///             X-Forwarded-For（取最左一段，即最初的客户端）、X-Real-IP，
            ///             两个头都缺失 / 为空才回退 socket 地址
            /// @param[in] req Beast 解析得到的 request
            /// @param[in] socketIP 取自 remote_endpoint 的地址
            /// @param[in] trustProxy 是否信任代理头
            /// @return 用于填充 Url::requestIP 的字符串
            /// @warning    代理头可被客户端伪造：只在服务确实位于可信反向代理之后时才打开 trustProxy
            template <class Request>
    inline std::string ResolveClientIP(const Request& req, const std::string& socketIP, bool trustProxy)
            {
                if (!trustProxy)
                {
                    return socketIP;
                }

                // X-Forwarded-For 形如 "client, proxy1, proxy2"，最左边才是原始客户端
                std::string xff = TrimCopy(std::string(req["X-Forwarded-For"]));
                if (!xff.empty())
                {
                    const auto comma = xff.find(',');
                    if (comma != std::string::npos)
                    {
                        xff.resize(comma);
                    }
                    xff = TrimCopy(xff);
                    if (!xff.empty())
                    {
                        return xff;
                    }
                }

                // 退化到 Nginx 常用的 X-Real-IP
                std::string xri = TrimCopy(std::string(req["X-Real-IP"]));
                if (!xri.empty())
                {
                    return xri;
                }

                return socketIP;
            }


} // namespace Net::Server::HttpServer
