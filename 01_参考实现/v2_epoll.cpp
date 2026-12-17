// v2_epoll.cpp —— 六块地图的 ① ② ③ ⑥：epoll + 非阻塞，一个线程看住多个 fd
//
// 和 V1 的区别只有一句：**"等"这件事从我的线程挪进了内核。**
//   V1  ：我蹲在 accept / recv 上睡，只能等一个 fd
//   V1.5：我不睡了，转圈问，CPU 100%，还是一个 fd
//   V2  ：我告诉内核"这堆 fd 我都要"，然后在 epoll_wait 上睡；谁有事内核叫醒我
//
// 本版仍然**不做**的三件事（留给后面的版本）：
//   - 不做读写缓冲区（send 写不完就丢，V3 用缓冲区解决）
//   - 不做 Reactor 拆分（还是一个 main，V4 拆）
//   - 不用 ET（先用 LT 默认模式）
//
// 编译：g++ -std=c++17 -g -O0 -Wall v2_epoll.cpp -o v2_epoll
// 实验前清场：pkill -x v1_echo; pkill -x v1_noblock; pkill -x v2_epoll; ss -ltn | grep 8080

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>

// 把 fd 改成非阻塞：没数据时 recv 立刻返回 -1/EAGAIN，而不是挂住线程
static bool set_nonblock(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

// 把 fd 从 epoll 里摘掉再关。顺序不能反：关了再摘，可能摘到别人复用的同一个号
static void close_fd(int epfd, int fd, const char* why) {
    std::printf("[server] close fd=%d (%s)\n", fd, why);
    ::epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);
    ::close(fd);
}

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    // ---------- ① 监听（和 V1 一样）----------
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
    if (!set_nonblock(listen_fd)) {
        std::perror("fcntl(listen_fd)");
        return 1;
    }

    // ---------- ⑥ 建 epoll，先只登记"监听 fd 可读"这一件事 ----------
    int epfd = ::epoll_create1(0);
    if (epfd < 0) {
        std::perror("epoll_create1");
        return 1;
    }
    epoll_event ev{};
    ev.events = EPOLLIN;   // 关心"可读"
    ev.data.fd = listen_fd;
    if (::epoll_ctl(epfd, EPOLL_CTL_ADD, listen_fd, &ev) < 0) {
        std::perror("epoll_ctl ADD listen_fd");
        return 1;
    }
    std::printf("[server] listening on 0.0.0.0:8080  listen_fd=%d  epfd=%d\n", listen_fd,
                epfd);

    epoll_event events[64];
    for (;;) {
        // ===== 全程序唯一"睡觉"的地方。传 -1 = 没事件就一直睡 =====
        int n = ::epoll_wait(epfd, events, 64, -1);
        if (n < 0) {
            if (errno == EINTR) continue;
            std::perror("epoll_wait");
            break;
        }

        for (int i = 0; i < n; ++i) {
            int fd = events[i].data.fd;

            if (events[i].events & (EPOLLERR | EPOLLHUP)) {
                if (fd != listen_fd) close_fd(epfd, fd, "EPOLLERR/HUP");
                continue;
            }

            // ---------- ② 接入 ----------
            if (fd == listen_fd) {
                // 非阻塞的 accept：可能一次来了好几个，所以要一直取到 EAGAIN
                for (;;) {
                    sockaddr_in peer{};
                    socklen_t peer_len = sizeof(peer);
                    int conn_fd = ::accept(listen_fd, (sockaddr*)&peer, &peer_len);
                    if (conn_fd < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;  // 取完了
                        std::perror("accept");
                        break;
                    }
                    set_nonblock(conn_fd);

                    epoll_event cev{};
                    cev.events = EPOLLIN;   // 先把这条连接登记成"可读时叫我"
                    cev.data.fd = conn_fd;
                    if (::epoll_ctl(epfd, EPOLL_CTL_ADD, conn_fd, &cev) < 0) {
                        std::perror("epoll_ctl ADD conn_fd");
                        ::close(conn_fd);
                        continue;
                    }

                    char ip[INET_ADDRSTRLEN] = {0};
                    ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
                    std::printf("[server] accept conn_fd=%d from %s:%d\n", conn_fd, ip,
                                ntohs(peer.sin_port));
                }
                continue;
            }

            // ---------- ③ 读 + 回 ----------
            char buf[4096];
            ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
            if (r == 0) {
                close_fd(epfd, fd, "peer closed");
                continue;
            }
            if (r < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) continue;  // LT 模式下很少走到这
                close_fd(epfd, fd, "recv error");
                continue;
            }
            std::printf("[server] fd=%d read %zd bytes\n", fd, r);

            // 简化版：直接把读到的原样 send 回去。
            // ⚠️ 写不完的话，这一版是**丢掉剩下那部分**的 —— V3 才用写缓冲区解决。
            ssize_t off = 0;
            while (off < r) {
                ssize_t w = ::send(fd, buf + off, (size_t)(r - off), 0);
                if (w > 0) {
                    off += w;
                    continue;
                }
                if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    std::printf("[server] fd=%d 发送缓冲满，剩下的 %zd 字节被丢掉（V3 修）\n",
                                fd, r - off);
                    break;
                }
                std::perror("send");
                break;
            }
        }
    }

    ::close(epfd);
    ::close(listen_fd);
    return 0;
}