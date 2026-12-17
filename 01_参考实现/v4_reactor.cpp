// v4_reactor.cpp —— V4：把 V3b 那 200 行的 main 拆成五个类
//
// ★ 功能一行没变。跑起来的行为和 v3_buffer.cpp 完全一样（echo + 按 '\n' 定界 + 写缓冲）。
//   变的只有结构：事件来了"谁调谁"，从 if/else 变成查表 + 回调。
//
// V3b 的四段，各自搬到了哪里：
//   ① epoll_wait + 遍历事件         → EventLoop::loop()
//   ② if (fd == listen_fd) accept   → Acceptor::handleRead()
//   ③ if (... & EPOLLOUT) try_flush → Connection::handleWrite()
//   ④ recv→append→while(find)→flush → Connection::handleRead()
//
// 新增的东西只有一个：Channel —— "一个 fd 的代理人"。
//   它只记三件事：我是几号 fd、我关心什么事件、出事了叫谁。
//   它【不判断】这个 fd 是监听还是连接 —— 这个区别在"谁创建了它"里就定死了。
//
// 为什么这么拆（面试会问）：
//   V3 里 epoll_wait 只给你一个"fd 号"，从"一个整数"到"该执行哪段代码"这一步，
//   V3 用 if 写死；V4 把它变成"fd → Channel*"的查表。
//   好处：以后加 eventfd / timerfd（V5 线程池要用），不用回来改 main 里的 if 链。
//
// 编译：g++ -std=c++17 -g -O0 -Wall v4_reactor.cpp -o v4_reactor
// 清场：pkill -x v3_buffer; pkill -x v4_reactor; ss -ltn | grep 8080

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


static const size_t kMaxInBuf = 64 * 1024;  // 收件箱攒到 64KB 还没有 '\n' = 协议错了

// ============================================================================
// 0. 小工具（和 V3b 一模一样，只是从"到处传 epfd"变成"类自己持有 loop"）
// ============================================================================

static bool set_nonblock(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

// ============================================================================
// 1. Channel —— 一个 fd 的"代理人"
//    只存三样：fd、我关心的事件、出事叫谁。不含任何业务逻辑。
// ============================================================================

class EventLoop;

class Channel {
public:     
    Channel(EventLoop* loop, int fd) : loop_(loop), fd_(fd) {}

    int fd() const { return fd_; }
    uint32_t events() const { return events_; }

    // ── 出事叫谁 ──
    void setReadCallback(std::function<void()> cb) { readCb_ = std::move(cb); }
    void setWriteCallback(std::function<void()> cb) { writeCb_ = std::move(cb); }

    // ── 我关心什么（这三个函数就是 V3 里那些 epoll_ctl ADD/MOD 的替身）──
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
    void disableAll() {  // 相当于 V3 里的 EPOLL_CTL_DEL
        events_ = 0;
        update();
    }

    // ── 内核说"这个 fd 有事了"，从这里进来 ──
    void handleEvent(uint32_t revents) {
        if (revents & (EPOLLERR | EPOLLHUP)) {
            // 出错/挂断：交给读回调，它 recv 时会拿到 0 或 -1，由它决定关不关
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
    void update();  // 定义在 EventLoop 之后（需要调 loop_->updateChannel）

    EventLoop* loop_;
    int fd_;
    uint32_t events_ = 0;
    std::function<void()> readCb_;
    std::function<void()> writeCb_;
};

// ============================================================================
// 2. EventLoop —— V3 的 ①：epoll_wait + 遍历事件
//    它不认识 Acceptor，也不认识 Connection，只认识 Channel。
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
                if (it == channels_.end()) continue;  // 已经注销了
                it->second->handleEvent(events[i].events);
            }
            // ★ 派发完这一轮，再处理"死掉的连接"。
            //   绝对不能在上面的循环里 delete —— 那等于在自己的方法里销毁自己。
            if (postDispatch_) postDispatch_();
        }
    }

    void updateChannel(Channel* ch) {
        int fd = ch->fd();
        uint32_t ev = ch->events();

        if (ev == 0) {  // 什么都不关心了 = 注销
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

    // 每轮派发之后要做的事（EchoServer 用它清理已关闭的连接）
    void setPostDispatch(std::function<void()> f) { postDispatch_ = std::move(f); }

private:
    int epfd_ = -1;
    std::unordered_map<int, Channel*> channels_;  // fd → 代理人
    std::function<void()> postDispatch_;
};

void Channel::update() { loop_->updateChannel(this); }

// ============================================================================
// 3. Acceptor —— V3 的 ②：管 listen_fd，只负责"接客"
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

        // 给监听 fd 造一个代理人：出事就叫我 handleRead
        channel_ = new Channel(loop_, listenFd_);
        channel_->setReadCallback([this] { handleRead(); });
        channel_->enableReading();

        std::printf("[server] listening 8080  listen_fd=%d\n", listenFd_);
    }

    ~Acceptor() {
        if (channel_) {
            channel_->disableAll();  // 从 epoll 摘掉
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
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;  // 取空了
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
// 4. Connection —— V3 的 ③④：管一条 conn_fd，收 → 切 → 发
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
            if (!closed_) channel_->disableAll();  // 正常关掉的已经在 shutdown 里摘过了
            delete channel_;
        }
        if (!closed_ && fd_ >= 0) ::close(fd_);
    }

    int fd() const { return fd_; }
    void setCloseCallback(std::function<void(int)> cb) { closeCb_ = std::move(cb); }

    // V3 的 ④：recv → append → 按 '\n' 切 → 进发件箱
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

        size_t pos;
        while ((pos = in_.find('\n')) != std::string::npos) {
            std::string msg = in_.substr(0, pos + 1);
            in_.erase(0, pos + 1);
            std::printf("[conn fd=%d] 切出 %zu 字节，收件箱还剩 %zu\n", fd_, msg.size(),
                        in_.size());
            out_.append(msg);  // 先塞发件箱，不直接 send
        }

        flush();
    }

    // V3 的 ③：把发件箱往内核倒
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
                // 内核发送缓冲满：登记"可写"，等内核叫我们
                std::printf("[conn fd=%d] 发件箱还剩 %zu 字节，登记 EPOLLOUT\n", fd_,
                            out_.size());
                channel_->enableWriting();
                return;
            }
            shutdownConn("send error");
            return;
        }
        // ★ 发件箱空了必须摘掉 EPOLLOUT，否则 LT 模式会一直唤醒（CPU 100%）
        channel_->disableWriting();
    }

    // 关掉这条连接。注意：这里【不 delete 自己】，只告诉老板"我死了"
    void shutdownConn(const char* why) {
        if (closed_) return;
        closed_ = true;
        std::printf("[server] close fd=%d (%s)\n", fd_, why);
        channel_->disableAll();  // 从 epoll 摘掉
        ::close(fd_);
        if (closeCb_) closeCb_(fd_);  // 老板负责在派发结束后删我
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
// 5. EchoServer —— 组装。main 里只剩这几行就是它的功劳
// ============================================================================

class EchoServer {
public:
    EchoServer(EventLoop* loop, uint16_t port) : loop_(loop), acceptor_(loop, port) {
        acceptor_.setNewConnectionCallback(
            [this](int fd, std::string who) { onNewConnection(fd, std::move(who)); });
        // 每轮派发完，统一清理已经关闭的连接
        loop_->setPostDispatch([this] { reapClosed(); });
    }

    void start() {}  // 监听已经在 Acceptor 构造时开始了

private:
    void onNewConnection(int fd, std::string who) {
        auto conn = std::make_unique<Connection>(loop_, fd);
        conn->setCloseCallback([this](int d) { dead_.push_back(d); });
        std::printf("[server] accept conn_fd=%d from %s\n", fd, who.c_str());
        conns_[fd] = std::move(conn);
    }

    void reapClosed() {
        for (int fd : dead_) {
            conns_.erase(fd);  // unique_ptr 析构 → Connection 析构 → Channel 释放
        }
        dead_.clear();
    }

    EventLoop* loop_;
    Acceptor acceptor_;
    std::unordered_map<int, std::unique_ptr<Connection>> conns_;
    std::vector<int> dead_;  // 待清理的 fd（延迟删除，避免自己删自己）
};

// ============================================================================
// 6. main —— V3 的两百行，现在只剩这六行
// ============================================================================

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    EventLoop loop;
    EchoServer server(&loop, 8080);
    server.start();
    loop.loop();

    return 0;
}