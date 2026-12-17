#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <string>
#include <unordered_map>

const size_t kMaxInBuf=64*1024;

struct Conn{
    int fd=-1;
    std::string in;
    std::string out;
};

std::unordered_map<int, Conn> g_conns;

bool set_nonblock(int fd){
    int flags=::fcntl(fd,F_GETFL,0);
    if(flags<0) return false;
    return ::fcntl(fd,F_SETFL,flags|O_NONBLOCK)>=0;
}

void set_epoll_interest(int epfd,int fd,uint32_t events){
    epoll_event ev{};
    ev.events=events;
    ev.data.fd=fd;
    ::epoll_ctl(epfd,EPOLL_CTL_MOD,fd,&ev);
}

void close_conn(int epfd,int fd,const char* why){
    std::printf("[server] close fd=%d (%s)\n",fd,why);
    ::epoll_ctl(epfd,EPOLL_CTL_DEL,fd,nullptr);
    g_conns.erase(fd);
    ::close(fd);
}

bool try_flush(int epfd,int fd,Conn& c){
    if(c.out.empty()) return true;

    while(!c.out.empty()){
        ssize_t w=::send(fd,c.out.data(),c.out.size(),0);
        if(w>0){
            c.out.erase(0,(size_t)w);
            continue;
        }
        if(w<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
            std::printf("[server] fd=%d 发件箱还剩 %zu 字节，登记 EPOLLOUT 等可写\n", fd,c.out.size());
            set_epoll_interest(epfd,fd,EPOLLIN|EPOLLOUT);
            return true;
        }
        close_conn(epfd,fd,"send error");
        return false;
    }
    set_epoll_interest(epfd,fd,EPOLLIN);
    return true;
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

    set_nonblock(listen_fd);

    int epfd=::epoll_create1(0);
    if(epfd<0){
        std::perror("epoll_create1");
        return 1;
    }

    epoll_event ev{};
    ev.events=EPOLLIN;
    ev.data.fd=listen_fd;
    ::epoll_ctl(epfd,EPOLL_CTL_ADD,listen_fd,&ev);
    std::printf("[server] listening 8080  listen_fd=%d  epfd=%d\n", listen_fd,epfd);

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
                if(fd!=listen_fd) close_conn(epfd,fd,"ERR/HUP");
                continue;
            }

            if(fd==listen_fd){
                for(;;){
                    sockaddr_in peer{};
                    socklen_t plan=sizeof(peer);
                    int c=::accept(listen_fd,(sockaddr*)&peer,&plan);
                    if(c<0){
                        if(errno==EAGAIN||errno==EWOULDBLOCK) break;
                        std::perror("accept");
                        break;
                    }
                    set_nonblock(c);
                    epoll_event cev{};
                    cev.events=EPOLLIN;
                    cev.data.fd=c;
                    if(::epoll_ctl(epfd,EPOLL_CTL_ADD,c,&cev)<0){
                        std::perror("epoll_ctl ADD");
                        ::close(c);
                        continue;
                    }
                    g_conns[c]=Conn{c,""};
                    char ip[INET_ADDRSTRLEN]={0};
                    ::inet_ntop(AF_INET,&peer.sin_addr,ip,sizeof(ip));
                    std::printf("[server] accept conn_fd=%d from %s:%d\n", c,ip,ntohs(peer.sin_port));
                }
                continue;
            }

            auto it=g_conns.find(fd);
            if(it==g_conns.end()) continue;
            Conn& conn=it->second;

            if(events[i].events&EPOLLOUT){
                if(!try_flush(epfd,fd,conn)) continue;
            }

            if (!(events[i].events & EPOLLIN)) continue;

            char buf[4096];
            ssize_t r=::recv(fd,buf,sizeof(buf),0);
            if(r==0){
                close_conn(epfd,fd,"peer closed");
                continue;
            }
            if(r<0){
                if(errno==EAGAIN||errno==EWOULDBLOCK) continue;
                close_conn(epfd,fd,"recv error");
                continue;
            }
            conn.in.append(buf,(size_t)r);
            std::printf("[server] fd=%d read %zd bytes, 缓冲里现在 %zu 字节\n", fd,r,conn.in.size());

            if(conn.in.size()>kMaxInBuf){
                close_conn(epfd,fd,"缓冲超 64KB 还没有分隔符");
                continue;
            }   

            size_t pos;
            while((pos=conn.in.find('\n'))!=std::string::npos){
                std::string msg=conn.in.substr(0,pos+1);
                conn.in.erase(0,pos+1);
                std::printf("[server] 切出一条完整消息 %zu 字节，缓冲还剩 %zu 字节\n", msg.size(),conn.in.size());
                conn.out.append(msg);
            }
                
            if(!try_flush(epfd,fd,conn)) continue;

            if(!conn.in.empty()){
                std::printf("[server] fd=%d 缓冲里还剩 %zu 字节，等下一批（这就是半包）\n", fd,conn.in.size());
            }
        }
    }

    ::close(epfd);
    ::close(listen_fd);
    return 0;
}