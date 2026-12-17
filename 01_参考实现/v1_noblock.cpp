// v1_noblock.cpp —— V1 的「非阻塞 + 死循环轮询」版（V1.5 台阶）
//
// 它只比 v1_echo.cpp 多改了三处，其余一字不动：
//   [改1] 多两个头文件：<fcntl.h> 拿 fcntl/O_NONBLOCK，<cerrno> 拿 errno/EAGAIN
//   [改2] accept 成功之后，把 conn_fd 设成非阻塞
//   [改3] recv 返回 EAGAIN 时 continue —— 立刻回去再问一遍，这就是 100% CPU 的来源
//
// 你要看到的四个现象：
//   1) 客户端连上但不发数据 → 程序不再卡住，recv 一直返回 -1/EAGAIN，日志里能看到它在空转
//   2) 另开一个终端 top，%CPU ≈ 100%
//   3) 把下面 USE_USLEEP 改成 1 重编译 → CPU 掉到 ~1%，但回显明显变慢
//   4) 这时另一个客户端连进来发 hello → 收不到
//      ← 第 4 条最重要：不卡 ≠ 能并发。要同时看住很多 fd，才需要 epoll
//
// 编译：g++ -std=c++17 -g -O0 -Wall v1_noblock.cpp -o v1_noblock
// 实验前清场：pkill -f v1_noblock; pkill -f v1_echo; ss -ltn | grep 8080

#include <arpa/inet.h>
#include <fcntl.h>  // [改1] fcntl / F_GETFL / F_SETFL / O_NONBLOCK
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>  // [改1] errno / EAGAIN
#include <cstdio>

// [改3 的开关] 0 = 不睡，死循环空转（CPU 100%）
//               1 = 每次空转睡 200ms（CPU 约 1%，但响应变慢）
#define USE_USLEEP 0

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    // ---------- ① 监听（和 v1_echo.cpp 完全一样）----------
    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        std::perror("socket");
        return 1;
    }

    int yes = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(8080);

    if (::bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        std::perror("bind");
        return 1;
    }
    if (::listen(listen_fd, 128) < 0) {
        std::perror("listen");
        return 1;
    }
    std::printf("[server] listening on 0.0.0.0:8080  listen_fd=%d\n", listen_fd);

    for (;;) {
        // ---------- ② 接入（和 v1_echo.cpp 完全一样）----------
        sockaddr_in peer{};
        socklen_t peer_len = sizeof(peer);
        int conn_fd = ::accept(listen_fd, (sockaddr*)&peer, &peer_len);
        if (conn_fd < 0) {
            std::perror("accept");
            continue;
        }
        char ip[INET_ADDRSTRLEN] = {0};
        ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        std::printf("[server] accept conn_fd=%d from %s:%d\n", conn_fd, ip,
                    ntohs(peer.sin_port));

        // ---------- [改2] 把这条连接设成非阻塞 ----------
        // 从此这个 fd 上的 recv 不会再把线程挂住：没数据就立刻返回 -1 / EAGAIN
        int flags = ::fcntl(conn_fd, F_GETFL, 0);
        if (flags < 0 || ::fcntl(conn_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
            std::perror("fcntl");
            ::close(conn_fd);
            continue;
        }

        // ---------- ③ 读 + 回 ----------
        char buf[4096];
        unsigned long spins = 0;  // 空转计数器：只为了让你"看见"它一直在问
        for (;;) {
            ssize_t n = ::recv(conn_fd, buf, sizeof(buf), 0);
            if (n == 0) {
                std::printf("[server] conn_fd=%d peer closed\n", conn_fd);
                break;
            }
            if (n < 0) {
                // ---------- [改3] 没数据：不睡，立刻再问一遍 ----------
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    ++spins;
                    const unsigned long report_every = USE_USLEEP ? 5UL : 1000000UL;
                    if (spins % report_every == 0) {
                        std::printf(
                            "[spin] 在 fd=%d 上已经空转 %lu 次，一个字节都没读到\n",
                            conn_fd, spins);
                    }
                    if (USE_USLEEP) {
                        ::usleep(200000);  // 每次空转睡 200ms
                    }
                    continue;
                }
                std::perror("recv");
                break;
            }
            std::printf("[server] conn_fd=%d read %zd bytes\n", conn_fd, n);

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
    }
}