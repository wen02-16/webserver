// v9c_http_db.cpp —— V9 第 3 步 (b)：V6 + SQLite 接线
//
// 这份文件是 v6_pool.cpp 的副本，只做了 7 处改动（★V9-1 到 ★V9-7）：
//   ★1 加 <sqlite3.h>
//   ★2 新增 Db 类：SQL → std::string，三档结局 200/404/500
//   ★3 buildResponse 改成吃 target + Db*，做路由 + 查库；新增 parseId / makeResponse
//   ★4 Connection 多一个 Db* db_（和 loop 一样是"借用"，不拥有）
//   ★5 投任务时把 db 一起拷进 lambda（裸指针，跟 loop 同一待遇）
//   ★6 HttpServer 多一个 Db* db_
//   ★7 main 里先声明 Db 再声明 EventLoop/HttpServer（析构顺序）
//
// 一句话：**V9 = V6 一字不动 + 在"算字符串"那一步插一条 SQL。**
//
// 下面这段是 v6_pool.cpp 原始说明，保留作对照：
//   V6 相对 v6c_pool_unsafe（会读到垃圾 fd 的那版），改了 6 处：
//   ① 加 sys/eventfd.h  ② EventLoop 多 wakeupFd_/pending_/runInLoop/doPending
//   ③ Connection 继承 enable_shared_from_this  ④ 投任务只传 [loop,wp,fd,msg]
//   ⑤ 新增 finishResponse（只主线程调）  ⑥ conns_ 用 shared_ptr
//   —— "worker 看不到 Connection 这个类型，它只算字符串"，这条在 V9 里仍然成立。
//
// 编译：g++ -std=c++17 -g -O0 -Wall -pthread v9c_http_db.cpp -lsqlite3 -o v9c_http_db
// 运行：./v9c_http_db ../data/app.db

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>      // ★1
#include <unistd.h>

#include <sqlite3.h>          // ★V9-1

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

// ─────────────────────────────────────────────────────────────
// ★V9-2 新增 Db 层：只干一件事，把 SQL 变成 std::string。
// 它不知道 HTTP 是什么 —— 这是 V6 那条铁律的延伸：
//   worker 只算字符串、不碰 Connection  →  Db 只产字符串、不碰 HTTP
// ★ 现在 3 个 worker 共用同一个 db_，这是第③块（事务）要处理的洞。
// ─────────────────────────────────────────────────────────────
class Db {
public:
    // 三档结局，跟 HTTP 状态码对齐
    struct Result { int code; std::string json; };

    explicit Db(const char* path){
        if(sqlite3_open(path,&db_)!=SQLITE_OK){
            err_=std::string("open: ")+(db_?sqlite3_errmsg(db_):"no handle");
            if(db_){ sqlite3_close(db_); db_=nullptr; }
        }
    }
    ~Db(){ if(db_) sqlite3_close(db_); }

    Db(const Db&)=delete;               // 一个句柄不能有两个主人
    Db& operator=(const Db&)=delete;

    bool good() const{return db_!=nullptr;}
    const std::string& lastError() const{return err_;}

    Result findUser(int id){
        Result out; out.code=500; out.json="{\"error\":\"db error\"}";

        sqlite3_stmt* st=nullptr;
        if(sqlite3_prepare_v2(db_,"SELECT id,name,email FROM user WHERE id = ?",-1,&st,nullptr)!=SQLITE_OK){
            err_=std::string("prepare: ")+sqlite3_errmsg(db_);
            out.json="{\"error\":\"prepare failed\"}";
            return out;                 // SQL 写错在这就返回，不往下走
        }
        sqlite3_bind_int(st,1,id);      // 问号从 1 数

        int rc=sqlite3_step(st);
        if(rc==SQLITE_ROW){             // 有数据 → 200
            const char* name=(const char*)sqlite3_column_text(st,1);
            const char* mail=(const char*)sqlite3_column_text(st,2);
            out.code=200;
            out.json="{\"id\":"+std::to_string(sqlite3_column_int(st,0))
                    +",\"name\":\""+std::string(name?name:"")+"\""
                    +",\"email\":\""+std::string(mail?mail:"")+"\"}";
        }else if(rc==SQLITE_DONE){      // 查不到 → 404（这不是错误）
            out.code=404;
            out.json="{\"error\":\"user not found\"}";
        }else{                          // 真出错（BUSY / ERROR）→ 500
            err_=std::string("step: ")+sqlite3_errmsg(db_);
            out.json="{\"error\":\"step failed\"}";
        }
        sqlite3_finalize(st);           // 列的指针上面已经拷进 std::string 了
        return out;
    }

private:
    sqlite3* db_=nullptr;
    std::string err_;
};

//HTTP请求行解析（纯函数：只读入参，不碰任何对象）
//V9 改动：多返回一个 target，上层要做路由
static std::string parseRequestline(int fd,const std::string&msg){
    size_t eol=msg.find("\r\n");
    std::string line=(eol==std::string::npos)?msg:msg.substr(0,eol);
    size_t sp1=line.find(' ');
    size_t sp2=(sp1==std::string::npos)?std::string::npos:line.find(' ',sp1+1);
    if(sp1==std::string::npos||sp2==std::string::npos){
        std::printf("[conn fd=%d] 请求行格式不对：%s\n",fd,line.c_str());
        return "";
    }
    std::string method=line.substr(0,sp1);
    std::string target=line.substr(sp1+1,sp2-sp1-1);
    std::string version=line.substr(sp2+1);
    std::printf("[conn fd=%d] 方法=%s  目标=%s  版本=%s\n",fd,method.c_str(),target.c_str(),version.c_str());
    return target;
}

//从 /user?id=3 里取出 3；取不到数字返回 -1
static int parseId(const std::string& target){
    size_t q=target.find('?');
    if(q==std::string::npos) return -1;
    size_t p=target.find("id=",q);
    if(p==std::string::npos) return -1;
    p+=3;
    int v=0; bool any=false;
    while(p<target.size()&&target[p]>='0'&&target[p]<='9'){
        v=v*10+(target[p]-'0'); ++p; any=true;
    }
    return any?v:-1;
}

//拼一个响应：状态行 + 两个头 + 空行 + 体（跟 V5 的写法一样，只是能换状态码了）
static std::string makeResponse(int code,const char* reason,const char* ctype,const std::string& body){
    std::string r;
    r+="HTTP/1.1 "+std::to_string(code)+" "+reason+"\r\n";
    r+="Content-Type: "; r+=ctype; r+="\r\n";
    r+="Content-Length: "+std::to_string(body.size())+"\r\n";
    r+="\r\n";
    r+=body;
    return r;
}

//★V9-3 V9 的核心：路由 + 查库 + 造响应。
//   它仍然跑在 worker 线程里，仍然只返回 std::string。
static std::string buildResponse(const std::string& target,Db* db){
    // 路由一：/ → 保留欢迎页，证明老功能没坏
    if(target.empty()||target=="/"){
        return makeResponse(200,"OK","text/html; charset=utf-8","<h1>hello from V9</h1>\n");
    }
    // 路由二：/user?id=N → 查库
    if(target=="/user"||target.compare(0,6,"/user?")==0){
        int id=parseId(target);
        if(id<0) return makeResponse(400,"Bad Request","application/json","{\"error\":\"missing id\"}");
        Db::Result r=db->findUser(id);
        if(r.code==200) return makeResponse(200,"OK","application/json",r.json);
        if(r.code==404) return makeResponse(404,"Not Found","application/json",r.json);
        return makeResponse(500,"Internal Server Error","application/json",r.json);
    }
    // 其它一律 404
    return makeResponse(404,"Not Found","application/json","{\"error\":\"no route\"}");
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
    Connection(EventLoop* loop,int fd,ThreadPool* pool,Db* db):loop_(loop),fd_(fd),pool_(pool),db_(db){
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

            Db* db = db_;                       // ★V9-5 裸指针，跟 loop 一样是借用
            pool_->submit([loop, wp, fdc, msg, db]{
                // 想看"并行"现象时，把下面这行打开（假活 1 秒）；定稿版保持关闭
                // usleep(1000000);
                std::string target = parseRequestline(fdc, msg);   // 纯函数，多返回 target
                std::string resp = buildResponse(target, db);      // 纯函数，查库 + 造响应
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
    Db* db_;                        // ★V9-4 每个连接拿到同一个 Db（和 loop 一样是借用）
    channel* channel_=nullptr;
    std::string in_;
    std::string out_;
    bool closed_=false;
    std::function<void(int)> closeCb_;
};

class HttpServer {
public:
    HttpServer(EventLoop* loop, uint16_t port, Db* db)
        : loop_(loop),
          pool_(std::make_unique<ThreadPool>(3)),
          acceptor_(loop, port),
          db_(db) {
        acceptor_.setNewConnectionCallback(
            [this](int fd, std::string who) { onNewConnection(fd, std::move(who)); });
        loop_->setPostDispatch([this] { reapClosed(); });
    }

    void start() {}

private:
    void onNewConnection(int fd, std::string who) {
        auto conn = std::make_shared<Connection>(loop_, fd, pool_.get(), db_);  // ★6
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
    Db* db_;                        // ★V9-6 借用，真正的 Db 在 main 里
};

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    // ★V9-7 db 必须比 server 先声明：server 析构要 join 3 个 worker，
    //   那些 worker 手里还可能有 db 指针。先声明 = 后析构 = 撑得住。
    //   （跟 V6 里 "loop 要在 server 之前声明" 是同一条规矩）
    const char* dbPath = (argc > 1) ? argv[1] : "../data/app.db";
    Db db(dbPath);
    if (!db.good()) {
        std::printf("[db] open failed: %s\n", db.lastError().c_str());
        return 1;
    }
    std::printf("[db] opened %s\n", dbPath);

    EventLoop loop;
    HttpServer server(&loop, 8080, &db);
    server.start();
    loop.loop();
    return 0;
}

