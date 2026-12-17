// v6_pool.cpp —— V6 第 3 步 (b)：方案 A，worker 不碰对象
//
// 相对 v6c_pool_unsafe（会读到垃圾 fd 的那版），改了 6 处（★标记）：
//
//   ★1 加 <sys/eventfd.h>
//   ★2 EventLoop 多了三样：wakeupFd_（唤醒用的 eventfd）、pending_（别的线程投过来的任务）、
//      runInLoop()（投递接口）、doPending()（主线程执行）
//   ★3 Connection 继承 enable_shared_from_this，能交出 weak_ptr
//   ★4 handleread 里提交任务的写法变了：
//        旧：submit([this, msg]{ ... 直接改 this->out_ ... })      ← this 被交给别的线程
//        新：submit([loop, wp, fd, msg]{ 只算 resp; loop->runInLoop(...) })
//   ★5 Connection 加 finishResponse(resp)：这个函数只由主线程调用
//   ★6 conns_ 从 unique_ptr 改成 shared_ptr
//
// 一句话：worker 从头到尾**看不到 Connection 这个类型**，它只算字符串；
//         写回连接这件事，由主线程在自己这一轮里做。
//
// 编译：g++ -std=c++17 -g -O0 -Wall -pthread v6_pool.cpp -o v6_pool

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>      // ★1
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>
#include <string>
#include <unordered_map>

#include <condition_variable>
#include <queue>
#include <thread>

static const size_t kMaxInBuf = 64 * 1024;

static bool set_nonblock(int fd){
    int flags=::fcntl(fd,F_GETFL,0);
    if(flags<0) return false;
    return ::fcntl(fd,F_SETFL,flags|O_NONBLOCK)>=0;
}

// 线程池（和 ex10 一样）
class ThreadPool {
public:
    explicit ThreadPool(int n) {
        for (int i = 0; i < n; ++i) workers_.emplace_back([this] { workerLoop(); });
    }
    ~ThreadPool() {
        { std::lock_guard<std::mutex> lk(mtx_); stop_ = true; }
        cv_.notify_all();
        for (auto& t : workers_) t.join();
    }
    void submit(std::function<void()> task) {
        { std::lock_guard<std::mutex> lk(mtx_); tasks_.push(std::move(task)); }
        cv_.notify_one();
    }
private:
    void workerLoop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk, [this] { return stop_ || !tasks_.empty(); });
                if (stop_ && tasks_.empty()) return;
                task = std::move(tasks_.front());
                tasks_.pop();
            }
            task();
        }
    }
    std::mutex mtx_;
    std::condition_variable cv_;
    std::queue<std::function<void()>> tasks_;
    std::vector<std::thread> workers_;
    bool stop_ = false;
};

//HTTP请求行解析（纯函数：只读入参，不碰任何对象）
static void parseRequestline(int fd,const std::string&msg){
    size_t eol=msg.find("\r\n");
    std::string line=(eol==std::string::npos)?msg:msg.substr(0,eol);
    size_t sp1=line.find(' ');
    size_t sp2=(sp1==std::string::npos)?std::string::npos:line.find(' ',sp1+1);
    if(sp1==std::string::npos||sp2==std::string::npos){
        std::printf("[conn fd=%d] 请求行格式不对：%s\n",fd,line.c_str());
        return;
    }
    std::string method=line.substr(0,sp1);
    std::string target=line.substr(sp1+1,sp2-sp1-1);
    std::string version=line.substr(sp2+1);
    std::printf("[conn fd=%d] 方法=%s  目标=%s  版本=%s\n",fd,method.c_str(),target.c_str(),version.c_str());
}

static std::string buildResponse(){
    const std::string body="<h1>hello from V5</h1>\n";
    std::string r;
    r+="HTTP/1.1 200 OK\r\n";
    r+="Content-Type: text/html; charset=utf-8\r\n";
    r+="Content-Length: "+std::to_string(body.size())+"\r\n";
    r+="\r\n";
    r+=body;
    return r;
}

class EventLoop;

class channel{
public:
    channel(EventLoop* loop,int fd):loop_(loop),fd_(fd){}

    int fd() const{return fd_;}
    uint32_t events() const{return events_;}

    void setReadCallback(std::function<void()> cb){readCb_=std::move(cb);}
    void setWriteCallback(std::function<void()> cb){writeCb_=std::move(cb);}

    void enableReading(){ events_|=EPOLLIN; update(); }
    void enableWriting(){ events_|=EPOLLOUT; update(); }
    void disableWriting(){ events_&=~EPOLLOUT; update(); }
    void disableAll(){ events_=0; update(); }

    void handleEvent(uint32_t revents){
        if(revents&(EPOLLERR|EPOLLHUP)){
            if(readCb_) readCb_();
            return;
        }
        if(revents&EPOLLOUT){ if(writeCb_) writeCb_(); }
        if(revents&EPOLLIN){ if(readCb_) readCb_(); }
    }

private:
    void update();
    EventLoop* loop_;
    int fd_;
    uint32_t events_=0;
    std::function<void()> readCb_;
    std::function<void()> writeCb_;
};

// ★2 EventLoop 现在能"被别的线程投递任务"
class EventLoop{
public:
    EventLoop(){
        epfd_ = ::epoll_create1(0);
        if(epfd_<0) std::perror("epoll_create1");

        wakeupFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if(wakeupFd_<0) std::perror("eventfd");

        wakeupCh_ = new channel(this, wakeupFd_);
        wakeupCh_->setReadCallback([this]{ handleWakeup(); });
        wakeupCh_->enableReading();
    }

    ~EventLoop(){
        if(wakeupCh_){ wakeupCh_->disableAll(); delete wakeupCh_; }
        if(wakeupFd_>=0) ::close(wakeupFd_);
        if(epfd_>=0) ::close(epfd_);
    }

    void loop(){
        epoll_event events[64];
        for(;;){
            int n=::epoll_wait(epfd_,events,64,-1);
            if(n<0){
                if(errno==EINTR) continue;
                std::perror("epoll_wait");
                break;
            }
            for(int i=0;i<n;++i){
                int fd=events[i].data.fd;
                auto it=channels_.find(fd);
                if(it==channels_.end()) continue;
                it->second->handleEvent(events[i].events);
            }
            if(postDispatch_) postDispatch_();
            doPending();          // ★2 本轮派发完，执行别的线程投过来的任务
        }
    }

    // ★2 任何线程都可以调它：塞任务 + 写 eventfd 叫醒主线程
    void runInLoop(std::function<void()> f){
        {
            std::lock_guard<std::mutex> lk(pendingMtx_);
            pending_.push_back(std::move(f));
        }
        uint64_t one = 1;
        ::write(wakeupFd_, &one, sizeof(one));
    }

    void updatechannel(channel* ch){
        int fd=ch->fd();
        uint32_t ev=ch->events();
        if(ev==0){ removechannel(ch); return; }

        epoll_event e{};
        e.events=ev;
        e.data.fd=fd;

        auto it=channels_.find(fd);
        if(it==channels_.end()){
            if(::epoll_ctl(epfd_,EPOLL_CTL_ADD,fd,&e)<0) std::perror("epoll_ctl");
            else channels_[fd]=ch;
        }else{
            if(::epoll_ctl(epfd_,EPOLL_CTL_MOD,fd,&e)<0) std::perror("epoll_ctl");
        }
    }

    void removechannel(channel* ch){
        int fd=ch->fd();
        ::epoll_ctl(epfd_,EPOLL_CTL_DEL,fd,nullptr);
        channels_.erase(fd);
    }

    void setPostDispatch(std::function<void()> f){postDispatch_=std::move(f);}

private:
    void handleWakeup(){
        uint64_t v=0;
        while(::read(wakeupFd_,&v,sizeof(v))>0) { /* 读到 EAGAIN 为止，把计数清干净 */ }
    }

    void doPending(){
        std::vector<std::function<void()>> tasks;
        {
            std::lock_guard<std::mutex> lk(pendingMtx_);
            tasks.swap(pending_);       // 锁里只做交换，任务本身在锁外执行
        }
        for(auto& t:tasks) t();
    }

    int epfd_=-1;
    int wakeupFd_=-1;
    channel* wakeupCh_=nullptr;
    std::unordered_map<int,channel*> channels_;
    std::function<void()> postDispatch_;

    std::mutex pendingMtx_;
    std::vector<std::function<void()>> pending_;
};
void channel::update(){loop_->updatechannel(this);}

class Acceptor{
public:
    Acceptor(EventLoop* loop,uint16_t port):loop_(loop){
        listenFd_=::socket(AF_INET,SOCK_STREAM,0);
        if(listenFd_<0){ std::perror("socket"); return; }
        int yes=1;
        ::setsockopt(listenFd_,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family=AF_INET;
        addr.sin_addr.s_addr=htonl(INADDR_ANY);
        addr.sin_port=htons(port);
        if(::bind(listenFd_,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0){ std::perror("bind"); return; }
        if(::listen(listenFd_,SOMAXCONN)<0){ std::perror("listen"); return; }
        set_nonblock(listenFd_);

        channel_=new channel(loop_,listenFd_);
        channel_->setReadCallback([this]{handleread();});
        channel_->enableReading();

        std::printf("[server] listening %d  listen_fd=%d\n",port,listenFd_);
    }

    ~Acceptor(){
        if(channel_){ channel_->disableAll(); delete channel_; }
        if(listenFd_>=0) ::close(listenFd_);
    }

    void setNewConnectionCallback(std::function<void(int,std::string)> cb){newConnCb_=std::move(cb);}

private:
    void handleread(){
        for(;;){
            sockaddr_in peer{};
            socklen_t plen=sizeof(peer);
            int c=::accept(listenFd_,reinterpret_cast<sockaddr*>(&peer),&plen);
            if(c<0){
                if(errno==EAGAIN||errno==EWOULDBLOCK) break;
                std::perror("accept");
                break;
            }
            char ip[INET_ADDRSTRLEN]={0};
            ::inet_ntop(AF_INET,&peer.sin_addr,ip,sizeof(ip));
            char who[64];
            std::snprintf(who,sizeof(who),"%s:%d",ip,ntohs(peer.sin_port));
            if(newConnCb_) newConnCb_(c,std::string(who));
        }
    }

    EventLoop* loop_;
    int listenFd_=-1;
    channel* channel_=nullptr;
    std::function<void(int,std::string)> newConnCb_;
};

// ★3 继承 enable_shared_from_this：能交出 weak_ptr 让别人"看一眼"
class Connection : public std::enable_shared_from_this<Connection> {
public:
    Connection(EventLoop* loop,int fd,ThreadPool* pool):loop_(loop),fd_(fd),pool_(pool){
        set_nonblock(fd_);
        channel_=new channel(loop_,fd_);
        channel_->setReadCallback([this]{handleread();});
        channel_->setWriteCallback([this]{handlewrite();});
        channel_->enableReading();
    }

    ~Connection(){
        if(channel_){
            if(!closed_) channel_->disableAll();
            delete channel_;
        }
        if(!closed_&&fd_>=0) ::close(fd_);
    }

    int fd() const{return fd_;}
    void setCloseCallback(std::function<void(int)> cb){closeCb_=std::move(cb);}

    void handleread(){
        if(closed_) return;

        char buf[4096];
        ssize_t r=::recv(fd_,buf,sizeof(buf),0);
        if(r==0){ shutdownConn("peer closed"); return; }
        if(r<0){
            if(errno==EAGAIN||errno==EWOULDBLOCK) return;
            shutdownConn("recv error");
            return;
        }

        in_.append(buf,(size_t)r);
        if(in_.size()>kMaxInBuf){ shutdownConn("in buf > 64KB"); return; }

        size_t pos;
        while((pos=in_.find("\r\n\r\n"))!=std::string::npos){
            std::string msg=in_.substr(0,pos+4);
            in_.erase(0,pos+4);

            // ★4 worker 拿到的是：loop 指针、weak_ptr、fd 的拷贝、msg 的拷贝
            //    没有 this，没有 Connection*，没有 shared_ptr 的所有权
            EventLoop* loop = loop_;
            std::weak_ptr<Connection> wp = weak_from_this();
            int fdc = fd_;

            pool_->submit([loop, wp, fdc, msg]{
                // 想看"并行"现象时，把下面这行打开（假活 1 秒）；定稿版保持关闭
                // usleep(1000000);
                parseRequestline(fdc, msg);         // 纯函数
                std::string resp = buildResponse(); // 纯函数
                loop->runInLoop([wp, resp]{         // 交给主线程去写
                    if (auto self = wp.lock()) {    // ★ 房子还在吗？
                        self->finishResponse(resp);
                    }                               // 不在就悄悄丢弃，什么都不发生
                });
            });
        }
    }

    void handlewrite(){flush();}

    // ★5 只由主线程调用
    void finishResponse(const std::string& resp){
        if(closed_) return;
        out_ += resp;
        flush();
    }

private:
    void flush(){
        if(closed_) return;

        while(!out_.empty()){
            ssize_t w=::send(fd_,out_.data(),out_.size(),0);
            if(w>0){ out_.erase(0,(size_t)w); continue; }
            if(w<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
                channel_->enableWriting();
                return;
            }
            shutdownConn("send error");
            return;
        }
        channel_->disableWriting();
    }

    void shutdownConn(const char* why){
        if(closed_) return;
        closed_=true;
        std::printf("[server] close fd=%d (%s)\n",fd_,why);
        channel_->disableAll();
        ::close(fd_);
        if(closeCb_) closeCb_(fd_);
    }

    EventLoop* loop_;
    int fd_;
    ThreadPool* pool_;
    channel* channel_=nullptr;
    std::string in_;
    std::string out_;
    bool closed_=false;
    std::function<void(int)> closeCb_;
};

class HttpServer {
public:
    HttpServer(EventLoop* loop, uint16_t port)
        : loop_(loop),
          pool_(std::make_unique<ThreadPool>(3)),
          acceptor_(loop, port) {
        acceptor_.setNewConnectionCallback(
            [this](int fd, std::string who) { onNewConnection(fd, std::move(who)); });
        loop_->setPostDispatch([this] { reapClosed(); });
    }

    void start() {}

private:
    void onNewConnection(int fd, std::string who) {
        auto conn = std::make_shared<Connection>(loop_, fd, pool_.get());  // ★6
        conn->setCloseCallback([this](int d) { dead_.push_back(d); });
        std::printf("[server] accept conn_fd=%d from %s\n", fd, who.c_str());
        conns_[fd] = conn;
    }

    void reapClosed() {
        for (int fd : dead_) conns_.erase(fd);
        dead_.clear();
    }

    EventLoop* loop_;
    std::unique_ptr<ThreadPool> pool_;
    Acceptor acceptor_;
    std::unordered_map<int, std::shared_ptr<Connection>> conns_;   // ★6
    std::vector<int> dead_;
};

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    EventLoop loop;
    HttpServer server(&loop, 8080);
    server.start();
    loop.loop();
    return 0;
}

