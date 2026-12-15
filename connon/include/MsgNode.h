/// @file        MsgNode.h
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

#include "NetProtocol.h"

namespace Net
{

    /// @brief      消息体缓存
    /// @details    收发数据共用的逻辑层缓冲区，统一管理缓冲区指针、总长度、读取位置与消息ID，
    ///             派生出 RecvNode（接收）与 SendNode（发送）
    /// @note
    class MsgNode
    {
    public:
        /// @brief      构造函数（只有长度）
        /// @details    委托到 MsgNode(msg_id, max_len)，消息ID传 -1ULL 表示无效值
        /// @param[in] max_len 缓存的最大长度
        /// @warning    禁止传非正数，否则抛出 std::invalid_argument
        /// @note
        MsgNode(int max_len);

        /// @brief      构造函数（有消息ID和长度）
        /// @details    指定消息ID与缓存长度，并按长度申请缓冲区（内部调用 clear(max_len)）
        /// @param[in] msg_id 消息全局唯一ID
        /// @param[in] max_len 缓存的最大长度
        /// @warning    禁止传非正数，否则抛出 std::invalid_argument
        /// @note
        MsgNode(unsigned long long msg_id, int max_len);

        /// @brief      析构函数
        /// @details    释放消息体缓存
        /// @note
        virtual ~MsgNode();

        /// @brief      清空缓存
        /// @details    将缓存内容整块置零并复位读取位置
        /// @warning    缓冲区为空指针或长度非法时抛出 std::invalid_argument
        /// @note
        void clear();

        /// @brief      重新分配缓存区大小
        /// @details    释放旧缓冲区，按 len 重新申请（多申请 1 字节并把末位置 '\0'，便于按 C 字符串使用），
        ///             随后调用 clear() 清零并复位读取位置
        /// @param[in] len 新的缓存区长度（字节）
        /// @warning    禁止传非正数，否则抛出 std::invalid_argument
        /// @note       构造函数内部会调用；也可用于复用同一个缓存对象
        void clear(int len);

        /// @brief      设置当前读取位置
        /// @param[in] len 当前读取到的位置
        /// @note
        void setCurLen(int len);

        /// @brief      设置消息ID
        /// @param[in] id 消息全局唯一ID（形参不与成员同名，避免 C4458）
        /// @note
        void setID(unsigned long long id);

        /// @brief      获取缓存区指针
        /// @return     指向缓冲区首地址的指针
        /// @warning    禁止释放或越界访问
        /// @note
        char* getBuf();

        /// @brief      获取当前读取位置
        /// @return     当前读取位置
        /// @note
        int getCurLen() const;

        /// @brief      获取缓存区总长度
        /// @return     缓冲区总长度
        /// @note
        int getTotalLen() const;

        /// @brief      获取消息ID
        /// @return     消息全局唯一ID
        /// @note
        unsigned long long getID() const;

        /// @brief      禁用拷贝构造函数
        /// @details    消息体缓存独占资源，禁止拷贝
        /// @note
        MsgNode(const MsgNode&) = delete;

        /// @brief      禁用拷贝赋值函数
        /// @details    消息体缓存独占资源，禁止拷贝赋值
        /// @note
        MsgNode& operator=(const MsgNode&) = delete;

    protected:
        /// @brief      消息体缓存
        /// @details    存储消息数据的缓冲区
        /// @warning    由本类管理，禁止外部释放
        /// @note
        char* buf = nullptr;

        /// @brief      缓存数据大小
        /// @details    缓冲区的总长度
        /// @note
        int total_len = 0;

        /// @brief      当前读取位置
        /// @details    当前已读取/写入到的位置
        /// @note
        int cur_len = 0;

        /// @brief      消息ID
        /// @details    消息全局唯一ID
        /// @note
        unsigned long long msg_id = 0;
    };

    /// @brief      接收节点
    /// @details    继承自 MsgNode，用于读取数据时构造的逻辑层缓存
    /// @note
    class RecvNode : public MsgNode
    {
    public:
        /// @brief      构造函数（有消息ID和长度）
        /// @param[in] msg_id 消息全局唯一ID
        /// @param[in] max_len 缓存的最大长度
        /// @note
        RecvNode(unsigned long long msg_id, int max_len);

        /// @brief      构造函数（只有长度）
        /// @param[in] max_len 缓存的最大长度
        /// @note
        RecvNode(int max_len);

    private:
    };

    /// @brief      发送节点
    /// @details    继承自 MsgNode，用于发送数据时构造的逻辑层缓存
    /// @note
    class SendNode : public MsgNode
    {
    public:
        /// @brief      构造函数
        /// @param[in] msg_id 消息全局唯一ID
        /// @param[in] max_len 缓存的最大长度
        /// @note
        SendNode(unsigned long long msg_id, int max_len);

    private:
    };


} // namespace Net
