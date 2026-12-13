/// @file        NetConnection.cpp
/// @brief       网络通讯连接核心实现（消息缓存、读写、发送队列）
/// @author      jyoushitou
/// @date        2026-09-16
/// @copyright   Copyright (c) 2026

// 头文件
#include "NetConnection.h"

#include <cstring>
#include <cstdint>
#include <stdexcept>

#include <boost/asio.hpp>

#include "Utils.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h> // htonl / ntohl
#else
#include <arpa/inet.h> // htonl / ntohl
#endif

#include "MsgNode.h"

namespace Net
{
    /// @brief      构造函数（只有长度）
    /// @details    委托到 MsgNode(msg_id, max_len)，消息ID传 MSG_ID_INVALID（全 1）表示无效值
    /// @param[in] max_len 缓存的最大长度
    /// @note       用 ~0ULL 而不是 -1ULL：后者对无符号取负会触发 MSVC C4146 告警
    MsgNode::MsgNode(int max_len) : MsgNode(MSG_ID_INVALID, max_len)
    {
    }
    /// @brief      构造函数（有消息ID和长度）
    /// @details    指定消息ID与缓存长度，并按长度申请缓冲区
    /// @param[in] msg_id 消息全局唯一ID
    /// @param[in] max_len 缓存的最大长度
    /// @warning    禁止传非正数，否则抛出 std::invalid_argument
    /// @note
    MsgNode::MsgNode(unsigned long long msg_id, int max_len)
    {
        // 将buf指针置空
        buf = nullptr;
        // 设置当前值
        cur_len = 0;
        // 设置消息ID
        this->msg_id = msg_id;

        clear(max_len);
    }
    /// @brief      获取缓存区指针
    /// @return     指向缓冲区首地址的指针
    /// @note
    char* MsgNode::getBuf()
    {
        return buf;
    }
    /// @brief      获取缓存区总长度
    /// @return     缓冲区总长度
    /// @note
    int MsgNode::getTotalLen() const
    {
        return total_len;
    }
    /// @brief      获取当前读取位置
    /// @return     当前读取位置
    /// @note
    int MsgNode::getCurLen() const
    {
        return cur_len;
    }
    /// @brief      获取消息ID
    /// @return     消息全局唯一ID
    /// @note
    unsigned long long MsgNode::getID() const
    {
        return msg_id;
    }
    /// @brief      设置当前读取位置
    /// @param[in] len 当前读取到的位置
    /// @note
    void MsgNode::setCurLen(int len)
    {
        cur_len = len;
    }
    /// @brief      设置消息ID
    /// @param[in] id 消息全局唯一ID（形参不与成员同名，避免 C4458）
    /// @note
    void MsgNode::setID(unsigned long long id)
    {
        msg_id = id;
    }
    /// @brief      析构函数
    /// @details    释放消息体缓存
    /// @note
    MsgNode::~MsgNode()
    {
        delete[] buf;
    }
    /// @brief      清空缓存
    /// @details    将缓存内容整块置零并复位读取位置
    /// @warning    缓冲区为空指针或长度非法时抛出 std::invalid_argument
    /// @note
    void MsgNode::clear()
    {
        // 判断buf是否有指针，且total_len有数据
        if (buf == nullptr)
        {
            throw std::invalid_argument("buf为悬空指针，请重新创建");
        }
        else if (total_len <= 0)
        {
            throw std::invalid_argument("total_len非法，当前total长度为" + std::to_string(total_len));
        }

        std::memset(buf, '\0', static_cast<std::size_t>(total_len));

        // 将读取指针复位
        cur_len = 0;
    }
    /// @brief      重新分配缓存区大小
    /// @details    释放旧缓冲区，按 len 重新申请 total_len + 1 字节并把末位置 '\0'，最后调用 clear() 清零
    /// @param[in] len 新的缓存区长度（字节）
    /// @warning    禁止传非正数，否则抛出 std::invalid_argument
    /// @note       构造函数内部会调用；也可用于复用同一个缓存对象
    void MsgNode::clear(int len)
    {
        // 防御性检查：len 必须为正数
        if (len <= 0)
        {
            throw std::invalid_argument("MsgNode: max_len 必须大于 0 ,当前total_len值为" + std::to_string(total_len));
        }

        if (buf != nullptr)
        {
            // 删除之前的缓存区大小
            delete[] buf;
            // 赋值避免指向野指针
            buf = nullptr;
        }

        // 设置新的缓冲区大小
        total_len = len;

        // 申请新的缓冲区大小
        buf = new char[total_len + 1];

        buf[total_len] = '\0';

        // 清理大小
        clear();
    }
    /// @brief      构造函数（有消息ID和长度）
    /// @param[in] msg_id 消息全局唯一ID
    /// @param[in] max_len 缓存的最大长度
    /// @note
    RecvNode::RecvNode(unsigned long long msg_id, int max_len) : MsgNode(msg_id, max_len)
    {
    }
    /// @brief      构造函数（只有长度）
    /// @param[in] max_len 缓存的最大长度
    /// @note
    RecvNode::RecvNode(int max_len) : MsgNode(max_len)
    {
    }
    /// @brief      构造函数
    /// @param[in] msg_id 消息全局唯一ID
    /// @param[in] max_len 缓存的最大长度
    /// @note
    SendNode::SendNode(unsigned long long msg_id, int max_len) : MsgNode(msg_id, max_len)
    {
    }

} // namespace Net
