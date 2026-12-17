
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/epoll.h>

#include <cstdio>
#include <cerrno>

static bool set_nonblock(int fd){
    int flags=fcntl(fd,F_GETFL,0);
    if(flags<0) return false;
    return fcntl(fd,F_SETFL,flags|O_NONBLOCK)>=0;
}

static void close_fd(int epfd,int fd,const char* why){
    std::printf("[server] close fd=%d (%s)\n",fd,why);
    ::epoll_ctl(epfd,EPOLL_CTL_DEL,fd,nullptr);
    ::close(fd);
}

int main(){
    setvbuf(stdout,nullptr,_IOLBF,0);

    int listen_fd=::socket(AF_INET,SOCK_STREAM,0);
    if(listen_fd<0){
        std::perror("socket");
        return 1;
    }

    int yes=1;
    ::setsockopt(listen_fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_addr.s_addr=htonl(INADDR_ANY);
    addr.sin_port=htons(8080);
    
    if(::bind(listen_fd,(sockaddr*)&addr,sizeof(addr))<0){
        std::perror("bind");
        return 1;
    }
    if(::listen(listen_fd,128)<0){
        std::perror("listen");
        return 1;
    }
    if(!set_nonblock(listen_fd)){
        std::perror("fcntl(listen_fd)");
        return 1;
    }

    int epfd=::epoll_create1(0);
    if(epfd<0){
        std::perror("epoll_create1");
        return 1;
    }
    epoll_event ev{};
    ev.events=EPOLLIN;
    ev.data.fd=listen_fd;
    if(::epoll_ctl(epfd,EPOLL_CTL_ADD,listen_fd,&ev)<0){
        std::perror("epoll_ctl ADD listen_fd");
        return 1;
    }
    std::printf("[server] listening on 0.0.0.0:8080  listen_fd=%d  epfd=%d\n", listen_fd,epfd);

    epoll_event events[64];

    for(;;){
        int n=::epoll_wait(epfd,events,64,-1);
        if(n<0){
            if(errno==EINTR) continue;
            std::perror("epoll_wait");
            break;
        }

        for(int i=0;i<n;i++){
            int fd=events[i].data.fd;
            if(events[i].events&(EPOLLERR|EPOLLHUP)){
                if(fd!=listen_fd) close_fd(epfd,fd,"EPOLLERR/HUP");
                continue;
            }
            if (fd == listen_fd) {
                for (;;) {
                    sockaddr_in peer{};
                    socklen_t peer_len = sizeof(peer);
                    int conn_fd = ::accept(listen_fd, (sockaddr*)&peer, &peer_len);
                    if (conn_fd < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;  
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
