// v1_echo.cpp —— 六块地图的 ① 监听 ② 接入 ③ 读+回（最小版，故意全是阻塞）
//
// 这一版唯一的任务：让你亲眼看到「一个连接能把整台服务器占住」。
// 它不解决任何并发问题，也不解析 HTTP。就 50 行，逐行读得完。
//
// 编译：g++ -std=c++17 -g -O0 -Wall v1_echo.cpp -o v1_echo
// 运行：./v1_echo
// 测试：另一个终端 nc 127.0.0.1 8080

#include <arpa/inet.h>    
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>


int main() {
    // 日志重定向到文件时 stdout 会变成"攒满 4KB 才写"，那样你就看不到实时日志了。
    // 改成按行刷 —— 这一行是你以后查"为什么日志没出来"时第一个想到的东西。
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    // ---------- ① 监听：占住端口，让内核替你排队 ----------
    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);  // AF_INET=IPv4, SOCK_STREAM=TCP
    if (listen_fd < 0) {
        std::perror("socket");
        return 1;
    }

    // 不设这个，服务刚停就重启会报 Address already in use（端口还在 TIME_WAIT 里）
    int yes = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);  // 本机任何网卡来的连接都接
    addr.sin_port = htons(8080);

    if (::bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        std::perror("bind");
        return 1;
    }
    if (::listen(listen_fd, 128) < 0) {  // 128 = backlog，还没被 accept 的连接最多排这么多个
        std::perror("listen");
        return 1;
    }
    std::printf("[server] listening on 0.0.0.0:8080  listen_fd=%d\n", listen_fd);

    for (;;) {
        // ---------- ② 接入：从全连接队列取一个「三次握手已完成」的连接 ----------
        sockaddr_in peer{};
        socklen_t peer_len = sizeof(peer);
        int conn_fd = ::accept(listen_fd, (sockaddr*)&peer, &peer_len);  // <<< 卡点 1
        if (conn_fd < 0) {
            std::perror("accept");
            continue;
        }
        char ip[INET_ADDRSTRLEN] = {0};
        ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        std::printf("[server] accept conn_fd=%d from %s:%d\n", conn_fd, ip,
                    ntohs(peer.sin_port));

        // ---------- ③ 读 + 回：recv 拿到多少字节，就把多少字节送回去 ----------
        char buf[4096];
        for (;;) {
            ssize_t n = ::recv(conn_fd, buf, sizeof(buf), 0);  // <<< 卡点 2
            if (n == 0) {  // 对端关掉了写方向
                std::printf("[server] conn_fd=%d peer closed\n", conn_fd);
                break;
            }
            if (n < 0) {
                std::perror("recv");
                break;
            }
            std::printf("[server] conn_fd=%d read %zd bytes\n", conn_fd, n);

            // send 也可能只写进去一部分，所以要循环（这一版先这么写，V2 会换成缓冲区）
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = ::send(conn_fd, buf + off, (size_t)(n - off), 0);
                if (w <= 0) {
                    std::perror("send");
                    break;
                }
                off += w;
            }
        }
        ::close(conn_fd);
        std::printf("[server] conn_fd=%d closed\n", conn_fd);

        // 注意：这一整段都在 accept 之后、下一个 accept 之前。
        // 所以这个客户端不关连接，你就永远回不到 accept —— 这就是 V1 的病。
    }
}