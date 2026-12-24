/// @file        NetMsgId.h
/// @brief       消息 ID 的唯一定义处：0 = 退出，1–999 特殊命令，1000 起业务
/// @details     Net 的 12 字节头部里只有 msg_id，没有"命令"字段，所以**ID 本身就是命令**：
///              0 固定为「退出」，1–999 由库/框架/应用分层占用，1000 起才是普通业务消息。
///              这个头文件是这段约定的单一来源：新增特殊 ID 只改这里，
///              服务端与客户端都从这里取名字，避免两端各写一份数字。
/// @author      jyoushitou
/// @date        2026-11-08
/// @copyright   Copyright (c) 2026
#pragma once

#include <array>
#include <string_view>

namespace Net
{
    /// @brief 业务消息的起始 ID
    /// @details 低于它的 ID 都属于保留区间，由库或框架定义语义
    inline constexpr unsigned long long kFirstBusinessMsgId = 1000ULL;

    /// @brief 保留区间上界（含）
    inline constexpr unsigned long long kReservedMsgIdMax = kFirstBusinessMsgId - 1ULL;

    /// @namespace   MsgId
    /// @brief       保留消息 ID 的命名与查询
    /// @details     这里只登记"库/框架自己会用"的 ID；业务 ID（>= 1000）不在此列
    /// @note        协议本身不校验区间（`toSend` 接受任意 uint64），区间是**约定**，
    ///              由服务端/客户端在业务层自行遵守
    namespace MsgId
    {
        /// @brief      保留 ID 枚举（全部已登记的库内保留 ID）
        /// @details    与下面同名常量一一对应，**数值只在这里写一次**（常量由枚举强转而来）；
        ///              用枚举做 switch 分发更直观，也不用在调用处写裸数字。
        /// @note       新增保留 ID 时：先在枚举里加一项，再让同名常量指向它
        enum class SpecialMsgId : unsigned long long
        {
            Exit = 0ULL,              ///< 退出：收到即关闭本次会话
            ServerTimeout = 1ULL,     ///< 服务端空闲超时提醒（发完即关闭）
            ServerBusyTimeout = 2ULL, ///< 服务端忙超时提醒（业务长时间未回包）
            CheckConnection = 3ULL,   ///< 连接测试：客户端连上后自动发的那条
        };

        /// @brief 退出：收到即关闭本次会话
        /// @details **0 是唯一的"退出"ID**：服务端收到它直接 closeSession()，不进入业务回调。
        ///          payload 仍可写 "EXIT"（旧约定的兼容路径），但只发 0 就已经足够。
        /// @note   取值来自 SpecialMsgId::Exit
        inline constexpr unsigned long long Exit = static_cast<unsigned long long>(SpecialMsgId::Exit);

        /// @brief 服务端空闲超时提醒
        /// @details 会话长时间没收到消息时，服务端先发一条提醒再关闭
        /// @note  取值来自 SpecialMsgId::ServerTimeout
        inline constexpr unsigned long long ServerTimeout = static_cast<unsigned long long>(SpecialMsgId::ServerTimeout);

        /// @brief 服务端忙超时提醒
        /// @details 业务回调长时间没回包时，服务端发这条提示后断开连接
        /// @note  取值来自 SpecialMsgId::ServerBusyTimeout
        inline constexpr unsigned long long ServerBusyTimeout =
            static_cast<unsigned long long>(SpecialMsgId::ServerBusyTimeout);

        /// @brief 连接测试：客户端连上后自动发的那条
        /// @details payload 为 startClient() 传入的文本（默认 "Check connection"）
        /// @note  历史上一度占用 ID 0；现在 0 让给"退出"，它挪到 3
        /// @note  取值来自 SpecialMsgId::CheckConnection
        inline constexpr unsigned long long CheckConnection = static_cast<unsigned long long>(SpecialMsgId::CheckConnection);

        /// @brief 一条保留 ID 的登记项
        struct Command
        {
            unsigned long long id;   ///< 消息 ID
            std::string_view name;   ///< 名字（日志 / 排查时用）
            std::string_view note;   ///< 语义说明
        };

        // ── 保留区 [0, 999] 的分段 ───────────────────────────────────────────
        // 0 单独固定为"退出"，1–999 才是特殊命令区，1000 起是普通业务：
        //   0       退出（Exit）
        //   1–9     库内部命令（目前已用 1/2/3）
        //   10–99   框架 / 网关命令（登录态、幂等键、链路追踪这类横切能力）
        //   100–999 应用自定义特殊命令（业务里全局广播、管理指令等）
        inline constexpr unsigned long long kLibraryIdBegin = 1ULL;        ///< 库内部命令起点（0 已固定给 Exit）
        inline constexpr unsigned long long kLibraryIdEnd = 9ULL;          ///< 库内部命令终点
        inline constexpr unsigned long long kFrameworkIdBegin = 10ULL;     ///< 框架命令起点
        inline constexpr unsigned long long kFrameworkIdEnd = 99ULL;       ///< 框架命令终点
        inline constexpr unsigned long long kApplicationIdBegin = 100ULL;  ///< 应用特殊命令起点
        inline constexpr unsigned long long kApplicationIdEnd = 999ULL;    ///< 应用特殊命令终点

        /// @brief 一个 msg_id 所属的区段
        enum class Range
        {
            Exit,        ///< 0：退出
            Library,     ///< [1, 9]    库内部
            Framework,   ///< [10, 99]  框架 / 网关
            Application, ///< [100, 999] 应用自定义特殊命令
            Business,    ///< [1000, ...] 普通业务消息
        };

        /// @brief  判断 msg_id 属于哪个区段
        /// @param  id 消息 ID
        /// @return 所属区段（永远有值，不会"未定义"）
        /// @note   编译期可用；`IsReserved()` 等价于 `Classify(id) != Range::Business`
        constexpr Range Classify(unsigned long long id) noexcept
        {
            if (id == Exit)
            {
                return Range::Exit;
            }
            if (id <= kLibraryIdEnd)
            {
                return Range::Library;
            }
            if (id <= kFrameworkIdEnd)
            {
                return Range::Framework;
            }
            if (id <= kApplicationIdEnd)
            {
                return Range::Application;
            }
            return Range::Business;
        }

        /// @brief  取区段名字（日志用）
        /// @param  range 区段
        /// @return 固定字符串
        constexpr std::string_view RangeName(Range range) noexcept
        {
            switch (range)
            {
            case Range::Exit:
                return "Exit";
            case Range::Library:
                return "Library";
            case Range::Framework:
                return "Framework";
            case Range::Application:
                return "Application";
            default:
                return "Business";
            }
        }

        /// @brief 已知的保留 ID 清单
        /// @details 新增特殊 ID 时**只在这里加一条**，并同步更新文档；
        ///          这样 `NameOf()` 自动可用，两端也不会各写一份数字
        inline constexpr std::array<Command, 4> kCommands{{
            {Exit, "Exit", "退出：收到即关闭会话（唯一的退出 ID）"},
            {ServerTimeout, "ServerTimeout", "服务端空闲超时提醒（发完即关闭）"},
            {ServerBusyTimeout, "ServerBusyTimeout", "服务端忙超时提醒（业务长时间未回包）"},
            {CheckConnection, "CheckConnection", "客户端连接成功后自动发送的连接测试"},
        }};

        /// @brief  判断是否落在保留区间（< 1000）
        /// @param  id 消息 ID
        /// @return 保留区间返回 true
        /// @note   编译期可用（constexpr）
        constexpr bool IsReserved(unsigned long long id) noexcept
        {
            return id < kFirstBusinessMsgId;
        }

        /// @brief  判断是否属于业务区间（>= 1000）
        /// @param  id 消息 ID
        /// @return 业务区间返回 true
        /// @note   编译期可用（constexpr）
        constexpr bool IsBusiness(unsigned long long id) noexcept
        {
            return id >= kFirstBusinessMsgId;
        }

        /// @brief  取消息 ID 的名字
        /// @param  id 消息 ID
        /// @return 已登记的保留 ID 返回其名字；
        ///         未登记的保留 ID 返回 "<reserved>"；业务 ID 返回 "<business>"
        /// @note   仅用于日志与排查，不要拿它做分支判断
        constexpr std::string_view NameOf(unsigned long long id) noexcept
        {
            for (const auto& command : kCommands)
            {
                if (command.id == id)
                {
                    return command.name;
                }
            }
            return IsReserved(id) ? std::string_view{"<reserved>"} : std::string_view{"<business>"};
        }
    } // namespace MsgId
} // namespace Net
