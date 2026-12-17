// ex01_listen.cpp —— 练习①：只做「监听」，不做 accept（**已填完版**）
//
// 你没填，我填了。你的任务是：把它跑起来 + 做下面 3 个变体，把现象记下来。
// 编译：g++ -std=c++17 -g -O0 -Wall ex01_listen.cpp -o ex01_listen
// 运行：./ex01_listen          另一个终端：ss -ltnp | grep 8080
//
// 变体实验（改一处、重编译、再看 ss）：
//   变体 A：把 INADDR_ANY 改成 INADDR_LOOPBACK   → 看 Local Address 变成了什么
//   变体 B：把 htons(8080) 改成 htons(0)          → 看端口变成了几（内核随机分配）
//   变体 C：把 8080 改成 9000                      → 看旧的 8080 还在不在

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    // ①-1 向内核要一个 TCP 端点。返回的是这个进程打开文件表里的一个下标（fd）。
    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);  // ← AF_INET=IPv4, SOCK_STREAM=TCP
    if (listen_fd < 0) {
        std::perror("socket");
        return 1;
    }

    // ①-2 允许复用处于 TIME_WAIT 的端口，否则重启服务会 Address already in use
    int yes = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    // ①-3 准备地址：端口 + IP 装进结构体（结构体只是参数载体）
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);      // 本机所有网卡
    addr.sin_port = htons(8080);                   // 端口按网络字节序（大端）排列

    // ①-4 把 fd 和 地址 绑起来，写进内核里的 socket 对象
    if (::bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        std::perror("bind");
        return 1;
    }

    // ①-5 切成"被动等连接"状态；128 = 已完成握手但还没被 accept 的连接，最多排 128 个
    if (::listen(listen_fd, 128) < 0) {
        std::perror("listen");
        return 1;
    }

    std::printf("[ex01] listening on 0.0.0.0:8080  listen_fd=%d\n", listen_fd);
    std::printf("[ex01] 另一个终端：ss -ltnp | grep 8080\n");
    std::printf("[ex01] 看这个进程的 fd 表：ls -l /proc/%d/fd\n", (int)::getpid());

    // 挂住：不 accept，就看监听状态在不在
    for (;;) {
        ::pause();  // 睡着等信号，Ctrl+C 打断
    }
}