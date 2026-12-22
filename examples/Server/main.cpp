/// @file        main.cpp
/// @brief       测试服务器入口（启动 TCP 服务、处理退出信号）
/// @author      jyoushitou
/// @date        2026-09-16
/// @copyright   Copyright (c) 2026

// examples/Server/main.cpp
#include "NetServer.h"
#include "NetServerIO.h"
#include "ServerFactory.h" // CreateServer
#include "ServerHandler.h" // 业务回调 HandleMessage
#include "Utils.h"

#include <boost/asio.hpp>

#include <memory>
#include <string>

/// @brief      服务ID的存放位置说明
/// @details    serviceID 由 vcpkg 的 jyoushitou-utils 包（Utils.dll）定义并导出：
///             Utils.h 里声明为 `extern Utils_API std::atomic<ServiceID> serviceID;`，
///             使用方只要在运行时赋值即可 —— 见 main() 里的 Utils::ServiceID::serviceID = Test。
/// @warning    dllimport 的导出符号禁止在消费侧再给定义：写了会直接编译报错（C2491），
///             即便绕过也会与 Utils.dll 内的定义冲突（LNK2005）。
///             只有回到「源码内置 / 静态库」形态时才需要在程序里补这份定义。

// 服务器监听端口
constexpr int ListenPort = 26990;

int main()
{
    // 初始化控制台、日志目录、退出事件与信号处理（含 Ctrl+C / 关闭窗口）
    // 注意：init() 内部会按「当前目录 → 可执行文件目录」自动加载 service.txt
    Utils::init();

    // service.txt 两种写法：name = Test（内置服务名）或 id = 2（编号）。
    // 读不到才回退到内置值——换部署环境只改文本文件，不用重新编译。
    const auto serviceCfg = Utils::ServiceID::currentServiceConfig();
    if (!serviceCfg.fromFile)
    {
        Utils::ServiceID::serviceID = Utils::ServiceID::Test;
        Utils::Out::Release::outWarn("未从 service.txt 读到服务编号（" + serviceCfg.error + "），回退为 Test");
    }
    Utils::Out::Release::outMsg("服务编号：" + Utils::ServiceID::serviceName());

    Utils::Out::Release::outMsg("正在启动通讯服务...");

    // 创建监听端点
    boost::asio::ip::tcp::endpoint ep(boost::asio::ip::tcp::v4(), ListenPort);

    // 业务回调：独立函数 HandleMessage（见 ServerHandler.h/.cpp），在 IO 线程中执行
    // 库只把消息交给回调，不会自动回包；回复需在回调内调用 session->reply()
    auto handler = std::make_shared<Net::Server::HandleFunction>(HandleMessage);

    // 创建服务器对象：io_context 由 CreateServer 内部创建并交给 Server 持有，
    // 这里只传监听端点与业务回调（会话空闲超时 60 秒、监控线程巡检周期 60 秒、每个会话发送队列上限 100MB）
    auto server = Net::Server::CreateServer(handler, ep, 60, 60, 1024 * 1024 * 100);

    // 注册优雅退出回调：收到退出信号时停止服务器
    // 用 weak_ptr 捕获：全局回调表没有反注册接口，按值捕获 shared_ptr 会让 Server 活过 main，
    // 于是在 io_context 销毁之后才析构 acceptor —— 那是 Asio 的经典 UB
    std::weak_ptr<Net::Server::Server> weakServer = server;
    Utils::Exit::registerStopCallback(
        [weakServer]()
        {
            if (auto s = weakServer.lock())
            {
                s->stop();
            }
        });

    // 启动服务器（内部启动失效会话监控线程，并开始 accept）
    // 注意：start() 会抛异常（端口被占用等），必须接住，否则未捕获异常直接 terminate
    try
    {
        server->start();
    }
    catch (const std::exception& e)
    {
        Utils::Out::Release::outErr(std::string("服务器启动失败（端口 ") + std::to_string(ListenPort) +
                                    " 可能已被占用）：" + e.what());
        return -1;
    }

    Utils::Out::Release::outMsg("服务器启动，监听端口 " + std::to_string(ListenPort) + " ...等待连接中");

    // IO 线程：由 IORunner 管理（独立线程 run、异常捕获、stop/join 收尾）
    // io_context 的所有权在 Server 里，通过 server->io() 取回
    Net::Server::IORunner ioRunner(server->io());

    // 主线程阻塞等待退出信号
    Utils::Exit::waitExit();

    Utils::Out::Release::outMsg("服务器正在退出...");

    // 停止服务器（幂等，可安全重复调用）
    server->stop();

    // 等待 IO 线程结束（幂等；析构时也会 stop + join）
    ioRunner.join();

    // 关键：让 Server 先于 io_context 析构（io 仍由 main 的 shared_ptr 持有，销毁顺序在其后）
    server.reset();

    Utils::Out::Release::outMsg("服务器退出");

    return 0;
}