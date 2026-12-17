// v5_http.cpp —— V5：最小 HTTP
//
// ★ 相对 v4_reactor.cpp，只改了一处：Connection::handleRead 里"怎么判断一条消息说完"。
//   V4：while (in_.find('\n'))           —— 收到一个换行就算一条消息
//   V5：while (in_.find("\r\n\r\n"))     —— 收到一个空行才算一条 HTTP 消息说完
//
// 为什么：TCP 只保证"字节按顺序到"，不保证"一条消息一次到"。
//        消息从哪开始、到哪结束，是 HTTP 自己规定的 —— 头后面一个空行。
//
// 本版仍然把整块原样 echo 回去，目的是先让你看清"客户端真实发来的一整块长什么样"。
// 下一步（V5②）才把这一块撕成请求行，再造一个真响应。
//
// 编译：g++ -std=c++17 -g -O0 -Wall v5_http.cpp -o v5_http
// 清场：pkill -x v4_reactor; pkill -x v5_http; ss -ltn | grep 8080

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <utility>
#include <vector>
#include <string>
#include <unordered_map>


static const size_t kMaxInBuf = 64 * 1024;  // 收件箱攒到 64KB 还没有空行 = 协议错了

// ============================================================================
// 0. 小工具
// ============================================================================

static bool set_nonblock(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

// ============================================================================
// 0.5 解析请求行
//
//    一个完整请求的第一行长这样：GET / HTTP/1.1
//    三段用空格隔开：方法  目标  版本
//    所以"拆"就是找两个空格，中间那段就是目标。
//
//    注意：msg 里可能没有这一行（格式不对/畸形请求），substr 越界会抛异常，
//    所以每一步都先判 npos，判不过就打印一行日志走人 —— 别让一个坏请求搞崩进程。
// ============================================================================

static void parseRequestLine(int fd, const std::string& msg) {
    // 1) 先把第一行单独截出来（到第一个 \r\n 为止）
    size_t eol = msg.find("\r\n");
    std::string line = (eol == std::string::npos) ? msg : msg.substr(0, eol);

    // 2) 找两个空格
    size_t sp1 = line.find(' ');
    size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        std::printf("[conn fd=%d] 请求行格式不对：%s\n", fd, line.c_str());
        return;
    }

    // 3) 三段
    std::string method  = line.substr(0, sp1);                  // GET
    std::string target  = line.substr(sp1 + 1, sp2 - sp1 - 1);  // /
    std::string version = line.substr(sp2 + 1);                 // HTTP/1.1

    std::printf("[conn fd=%d] 方法=%s  目标=%s  版本=%s\n", fd, method.c_str(),
                target.c_str(), version.c_str());
}

// ============================================================================
// 0.6 造一个响应
//
//    响应和请求同一个骨架：起始行 + 头 + 空行 + 体。
//    区别只在于起始行是"状态行"：HTTP/1.1  200  OK
//
//    为什么必须有 Content-Length：TCP 是字节流，对方不知道体在哪儿结束。
//    给了长度，浏览器才能收够就停；不给它就干等。
//
//    注意：Content-Length 数的是字节，不是字符。所以这里 body 先用纯 ASCII，
//    免得"中文 3 字节"这种坑提前出现。
// ============================================================================

static std::string buildResponse() {
    const std::string body = "<h1>hello from V5</h1>\n";

    std::string r;
    r += "HTTP/1.1 200 OK\r\n";                                  // 状态行
    r += "Content-Type: text/html; charset=utf-8\r\n";           // 告诉对方这是什么
    r += "Content-Length: " + std::to_string(body.size()) + "\r\n";  // 体多少字节
    r += "\r\n";                                                 // ← 空行：头到此为止
    r += body;                                                   // 体
    return r;
}

// ============================================================================
// 1. Channel —— 一个 fd 的"代理人"
// ============================================================================

class EventLoop;

class Channel {
public:
    Channel(EventLoop* loop, int fd) : loop_(loop), fd_(fd) {}

    int fd() const { return fd_; }
    uint32_t events() const { return events_; }

    void setReadCallback(std::function<void()> cb) { readCb_ = std::move(cb); }
    void setWriteCallback(std::function<void()> cb) { writeCb_ = std::move(cb); }

    void enableReading() {
        events_ |= EPOLLIN;
        update();
    }
    void enableWriting() {
        events_ |= EPOLLOUT;
        update();
    }
    void disableWriting() {
        events_ &= ~EPOLLOUT;
        update();
    }
    void disableAll() {
        events_ = 0;
        update();
    }

    void handleEvent(uint32_t revents) {
        if (revents & (EPOLLERR | EPOLLHUP)) {
            if (readCb_) readCb_();
            return;
        }
        if (revents & EPOLLOUT) {
            if (writeCb_) writeCb_();
        }
        if (revents & EPOLLIN) {
            if (readCb_) readCb_();
        }
    }

private:
    void update();

    EventLoop* loop_;
    int fd_;
    uint32_t events_ = 0;
    std::function<void()> readCb_;
    std::function<void()> writeCb_;
};

// ============================================================================
// 2. EventLoop
// ============================================================================

class EventLoop {
public:
    EventLoop() {
        epfd_ = ::epoll_create1(0);
        if (epfd_ < 0) std::perror("epoll_create1");
    }
    ~EventLoop() {
        if (epfd_ >= 0) ::close(epfd_);
    }

    void loop() {
        epoll_event events[64];
        for (;;) {
            int n = ::epoll_wait(epfd_, events, 64, -1);
            if (n < 0) {
                if (errno == EINTR) continue;
                std::perror("epoll_wait");
                break;
            }
            for (int i = 0; i < n; ++i) {
                int fd = events[i].data.fd;
                auto it = channels_.find(fd);
                if (it == channels_.end()) continue;
                it->second->handleEvent(events[i].events);
            }
            // ★ 派发完这一轮，再处理"死掉的连接"。
            if (postDispatch_) postDispatch_();
        }
    }

    void updateChannel(Channel* ch) {
        int fd = ch->fd();
        uint32_t ev = ch->events();

        if (ev == 0) {
            removeChannel(ch);
            return;
        }

        epoll_event e{};
        e.events = ev;
        e.data.fd = fd;

        auto it = channels_.find(fd);
        if (it == channels_.end()) {
            if (::epoll_ctl(epfd_, EPOLL_CTL_ADD, fd, &e) < 0) {
                std::perror("epoll_ctl ADD");
            } else {
                channels_[fd] = ch;
            }
        } else {
            if (::epoll_ctl(epfd_, EPOLL_CTL_MOD, fd, &e) < 0) {
                std::perror("epoll_ctl MOD");
            }
        }
    }

    void removeChannel(Channel* ch) {
        int fd = ch->fd();
        ::epoll_ctl(epfd_, EPOLL_CTL_DEL, fd, nullptr);
        channels_.erase(fd);
    }

    void setPostDispatch(std::function<void()> f) { postDispatch_ = std::move(f); }

private:
    int epfd_ = -1;
    std::unordered_map<int, Channel*> channels_;
    std::function<void()> postDispatch_;
};

void Channel::update() { loop_->updateChannel(this); }

// ============================================================================
// 3. Acceptor
// ============================================================================

class Acceptor {
public:
    Acceptor(EventLoop* loop, uint16_t port) : loop_(loop) {
        listenFd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listenFd_ < 0) {
            std::perror("socket");
            return;
        }
        int yes = 1;
        ::setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (::bind(listenFd_, (sockaddr*)&addr, sizeof(addr)) < 0) {
            std::perror("bind");
            return;
        }
        if (::listen(listenFd_, 128) < 0) {
            std::perror("listen");
            return;
        }
        set_nonblock(listenFd_);

        channel_ = new Channel(loop_, listenFd_);
        channel_->setReadCallback([this] { handleRead(); });
        channel_->enableReading();

        std::printf("[server] listening 8080  listen_fd=%d\n", listenFd_);
    }

    ~Acceptor() {
        if (channel_) {
            channel_->disableAll();
            delete channel_;
        }
        if (listenFd_ >= 0) ::close(listenFd_);
    }

    void setNewConnectionCallback(std::function<void(int, std::string)> cb) {
        newConnCb_ = std::move(cb);
    }

private:
    void handleRead() {
        for (;;) {
            sockaddr_in peer{};
            socklen_t plen = sizeof(peer);
            int c = ::accept(listenFd_, (sockaddr*)&peer, &plen);
            if (c < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                std::perror("accept");
                break;
            }
            char ip[INET_ADDRSTRLEN] = {0};
            ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
            char who[64];
            std::snprintf(who, sizeof(who), "%s:%d", ip, ntohs(peer.sin_port));
            if (newConnCb_) newConnCb_(c, std::string(who));
        }
    }

    EventLoop* loop_;
    int listenFd_ = -1;
    Channel* channel_ = nullptr;
    std::function<void(int, std::string)> newConnCb_;
};

// ============================================================================
// 4. Connection —— 收 → 切 → 发
//    ★ V5 唯一改动就在 handleRead 里那五行
// ============================================================================

class Connection {
public:
    Connection(EventLoop* loop, int fd) : loop_(loop), fd_(fd) {
        set_nonblock(fd_);
        channel_ = new Channel(loop_, fd_);
        channel_->setReadCallback([this] { handleRead(); });
        channel_->setWriteCallback([this] { handleWrite(); });
        channel_->enableReading();
    }

    ~Connection() {
        if (channel_) {
            if (!closed_) channel_->disableAll();
            delete channel_;
        }
        if (!closed_ && fd_ >= 0) ::close(fd_);
    }

    int fd() const { return fd_; }
    void setCloseCallback(std::function<void(int)> cb) { closeCb_ = std::move(cb); }

    void handleRead() {
        if (closed_) return;

        char buf[4096];
        ssize_t r = ::recv(fd_, buf, sizeof(buf), 0);
        if (r == 0) {
            shutdownConn("peer closed");
            return;
        }
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            shutdownConn("recv error");
            return;
        }

        in_.append(buf, (size_t)r);
        if (in_.size() > kMaxInBuf) {
            shutdownConn("in buf > 64KB");
            return;
        }

        // ★★★ V5 的改动只有这一段 ★★★
        // V4 是 in_.find('\n')：见到换行就切一条。
        // V5 是 in_.find("\r\n\r\n")：见到空行才切一条 —— 这是 HTTP 规定的消息边界。
        size_t pos;
        while ((pos = in_.find("\r\n\r\n")) != std::string::npos) {
            std::string msg = in_.substr(0, pos + 4);
            in_.erase(0, pos + 4);
            parseRequestLine(fd_, msg);  // 把第一行拆开打印
            out_.append(buildResponse());  // ← 不再回声，回一个真响应
        }
        // ★★★ 改动到此为止 ★★★

        flush();
    }

    void handleWrite() { flush(); }

private:
    void flush() {
        if (closed_) return;

        while (!out_.empty()) {
            ssize_t w = ::send(fd_, out_.data(), out_.size(), 0);
            if (w > 0) {
                out_.erase(0, (size_t)w);
                continue;
            }
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                std::printf("[conn fd=%d] 发件箱还剩 %zu 字节，登记 EPOLLOUT\n", fd_,
                            out_.size());
                channel_->enableWriting();
                return;
            }
            shutdownConn("send error");
            return;
        }
        channel_->disableWriting();
    }

    void shutdownConn(const char* why) {
        if (closed_) return;
        closed_ = true;
        std::printf("[server] close fd=%d (%s)\n", fd_, why);
        channel_->disableAll();
        ::close(fd_);
        if (closeCb_) closeCb_(fd_);
    }

    EventLoop* loop_;
    int fd_;
    Channel* channel_ = nullptr;
    std::string in_;            // 收件箱
    std::string out_;           // 发件箱
    bool closed_ = false;
    std::function<void(int)> closeCb_;
};

// ============================================================================
// 5. HttpServer —— 组装（名字从 EchoServer 改了，代码没变）
// ============================================================================

class HttpServer {
public:
    HttpServer(EventLoop* loop, uint16_t port) : loop_(loop), acceptor_(loop, port) {
        acceptor_.setNewConnectionCallback(
            [this](int fd, std::string who) { onNewConnection(fd, std::move(who)); });
        loop_->setPostDispatch([this] { reapClosed(); });
    }

    void start() {}

private:
    void onNewConnection(int fd, std::string who) {
        auto conn = std::make_unique<Connection>(loop_, fd);
        conn->setCloseCallback([this](int d) { dead_.push_back(d); });
        std::printf("[server] accept conn_fd=%d from %s\n", fd, who.c_str());
        conns_[fd] = std::move(conn);
    }

    void reapClosed() {
        for (int fd : dead_) {
            conns_.erase(fd);
        }
        dead_.clear();
    }

    EventLoop* loop_;
    Acceptor acceptor_;
    std::unordered_map<int, std::unique_ptr<Connection>> conns_;
    std::vector<int> dead_;
};

// ============================================================================
// 6. main
// ============================================================================

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    EventLoop loop;
    HttpServer server(&loop, 8080);
    server.start();
    loop.loop();

    return 0;
}