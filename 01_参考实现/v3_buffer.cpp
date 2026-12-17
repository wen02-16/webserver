// v3_buffer.cpp —— 六块 ③ 的完整版：**每条连接一读一写两个缓冲区**
//
// V2 的病：recv 一次返回多少，就原样 send 多少。只对"一次发完"的客户端成立。
//
// V3a（读缓冲）解决：**半包 / 粘包**
//   收到字节 → append 到 conn.in
//   in 里每出现一个 '\n' 就切出一条完整消息，剩下的留在 in 里等下一批
//
// V3b（写缓冲）解决：**send 只写进去一部分，剩下的不能丢**
//   切出的消息不再直接 send，先 append 到 conn.out（发件箱）
//   然后尽量往外倒；倒不动的（EAGAIN = 内核发送缓冲满）留着
//   这时才登记 EPOLLOUT，等内核说"现在能写了"再回来倒
//   ★ 发件箱空了必须立刻摘掉 EPOLLOUT —— 不摘的话 LT 会一直触发（可写是常态），CPU 100%
//
// 本版仍然不做：还没拆 Reactor（V4 才拆成一个 main 里的各种类）
//
// 编译：g++ -std=c++17 -g -O0 -Wall v3_buffer.cpp -o v3_buffer
// 清场：pkill -x v2_epoll; pkill -x v3_buffer; ss -ltn | grep 8080

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>

static const size_t kMaxInBuf = 64 * 1024;  // 攒到 64KB 还没有分隔符 = 协议错了，踢掉

// 一条连接的全部状态。V2 里只有 fd；V3a 加了 in；V3b 加了 out。
struct Conn {
    int fd = -1;
    std::string in;   // 收件箱：还没凑成一条消息的字节
    std::string out;  // 发件箱：要发但还没发完的字节
};

static std::unordered_map<int, Conn> g_conns;  // fd → 连接

static bool set_nonblock(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

// 改这条 fd 关注的事件。注意：只有还想着 EPOLLOUT 的时候才传 EPOLLOUT。
static void set_epoll_interest(int epfd, int fd, uint32_t events) {
    epoll_event ev{};
    ev.events = events;
    ev.data.fd = fd;
    ::epoll_ctl(epfd, EPOLL_CTL_MOD, fd, &ev);
}

static void close_conn(int epfd, int fd, const char* why) {
    std::printf("[server] close fd=%d (%s)\n", fd, why);
    ::epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);
    g_conns.erase(fd);
    ::close(fd);
}

// 尽量把 conn.out 倒进内核发送缓冲。返回 false 表示这条连接已经被关掉了。
static bool try_flush(int epfd, int fd, Conn& c) {
    if (c.out.empty()) return true;  // 没东西要发，连 EPOLLOUT 都不用管

    while (!c.out.empty()) {
        ssize_t w = ::send(fd, c.out.data(), c.out.size(), 0);
        if (w > 0) {
            c.out.erase(0, (size_t)w);  // 写进去多少就从发件箱删多少
            continue;
        }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            // 内核发送缓冲满了 —— 这是常态，不是错误。留着等可写事件。
            std::printf("[server] fd=%d 发件箱还剩 %zu 字节，登记 EPOLLOUT 等可写\n", fd,
                        c.out.size());
            set_epoll_interest(epfd, fd, EPOLLIN | EPOLLOUT);
            return true;
        }
        // w < 0 且不是 EAGAIN → 对端已断（EPIPE/ECONNRESET），这才是真错误
        std::perror("send");
        close_conn(epfd, fd, "send error");
        return false;
    }

    // ★ 发件箱空了：必须摘掉 EPOLLOUT，否则 LT 模式下"可写"是常态，会一直唤醒
    set_epoll_interest(epfd, fd, EPOLLIN);
    return true;
}

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    // ---------- ① 监听 ----------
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

    // ---------- ⑥ epoll ----------
    int epfd = ::epoll_create1(0);
    if (epfd < 0) {
        std::perror("epoll_create1");
        return 1;
    }
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;
    if (::epoll_ctl(epfd, EPOLL_CTL_ADD, listen_fd, &ev) < 0) {
        std::perror("epoll_ctl ADD listen_fd");
        return 1;
    }
    std::printf("[server] listening 8080  listen_fd=%d  epfd=%d\n", listen_fd, epfd);

    epoll_event events[64];
    for (;;) {
        int n = ::epoll_wait(epfd, events, 64, -1);
        if (n < 0) {
            if (errno == EINTR) continue;
            std::perror("epoll_wait");
            break;
        }
        for (int i = 0; i < n; ++i) {
            int fd = events[i].data.fd;
            if (events[i].events & (EPOLLERR | EPOLLHUP)) {
                if (fd != listen_fd) close_conn(epfd, fd, "ERR/HUP");
                continue;
            }

            // ---------- ② 接入 ----------
            if (fd == listen_fd) {
                for (;;) {
                    sockaddr_in peer{};
                    socklen_t plen = sizeof(peer);
                    int c = ::accept(listen_fd, (sockaddr*)&peer, &plen);
                    if (c < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        std::perror("accept");
                        break;
                    }
                    if (!set_nonblock(c)) {
                        std::perror("fcntl(conn)");
                        ::close(c);
                        continue;
                    }
                    epoll_event cev{};
                    cev.events = EPOLLIN;  // 新连接先只关心可读
                    cev.data.fd = c;
                    if (::epoll_ctl(epfd, EPOLL_CTL_ADD, c, &cev) < 0) {
                        std::perror("epoll_ctl ADD conn");
                        ::close(c);
                        continue;
                    }
                    g_conns[c] = Conn{c, "", ""};
                    char ip[INET_ADDRSTRLEN] = {0};
                    ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
                    std::printf("[server] accept conn_fd=%d from %s:%d\n", c, ip,
                                ntohs(peer.sin_port));
                }
                continue;
            }

            auto it = g_conns.find(fd);
            if (it == g_conns.end()) continue;
            Conn& conn = it->second;

            // ---------- ⑦ 可写：发件箱还有剩，接着倒 ----------
            if (events[i].events & EPOLLOUT) {
                if (!try_flush(epfd, fd, conn)) continue;  // 已经关了，别再碰 conn
            }

            // ---------- ③ 可读：先攒进收件箱，再按 '\n' 切 ----------
            if (!(events[i].events & EPOLLIN)) continue;

            char buf[4096];
            ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
            if (r == 0) {
                close_conn(epfd, fd, "peer closed");
                continue;
            }
            if (r < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
                close_conn(epfd, fd, "recv error");
                continue;
            }
            conn.in.append(buf, (size_t)r);
            std::printf("[server] fd=%d read %zd bytes, 收件箱现在 %zu 字节\n", fd, r,
                        conn.in.size());

            if (conn.in.size() > kMaxInBuf) {
                close_conn(epfd, fd, "收件箱超 64KB 还没有分隔符");
                continue;
            }

            // 每找到一行就切走一行；切不到就说明还没收全，留着等下一批
            size_t pos;
            while ((pos = conn.in.find('\n')) != std::string::npos) {
                std::string msg = conn.in.substr(0, pos + 1);  // 含 '\n'
                conn.in.erase(0, pos + 1);
                std::printf("[server] 切出一条完整消息 %zu 字节，收件箱还剩 %zu 字节\n",
                            msg.size(), conn.in.size());

                // ★ V3b 的关键一行：不再直接 send，先塞进发件箱
                conn.out.append(msg);
            }

            // 切完了，统一往内核倒一次（发不完的会被 try_flush 留着重试）
            if (!try_flush(epfd, fd, conn)) continue;

            if (!conn.in.empty()) {
                std::printf("[server] fd=%d 收件箱还剩 %zu 字节，等下一批（这就是半包）\n", fd,
                            conn.in.size());
            }
        }
    }

    ::close(epfd);
    ::close(listen_fd);
    return 0;
}