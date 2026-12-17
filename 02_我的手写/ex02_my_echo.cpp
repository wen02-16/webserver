#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cstdio>

int main(){

    //实时输出
    std::setvbuf(stdout,nullptr,_IOLBF,0);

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
    
    int is_bind=::bind(listen_fd,(sockaddr*)&addr,sizeof(addr));
    if(is_bind<0){
        std::perror("bind");
        return 1;
    }

    int is_listen=::listen(listen_fd,128);
    if(is_listen<0){
        std::perror("listen");
        return 1;
    }

    std::printf("[server] listening on 0.0.0.0:8080  listen_fd=%d\n", listen_fd);
    
    for(;;){
        sockaddr_in peer{};
        socklen_t peer_len=sizeof(peer);
        int conn_fd=::accept(listen_fd,(sockaddr*)&peer,&peer_len);
        if(conn_fd<0){
            std::perror("accept");
            continue;
        }

        char ip[INET_ADDRSTRLEN]={0};
        ::inet_ntop(AF_INET,&peer.sin_addr,ip,sizeof(ip));
        std::printf("[server] accept conn_fd=%d from %s:%d\n", conn_fd, ip,ntohs(peer.sin_port));

        char buf[4096];
        for(;;){
            ssize_t n=::recv(conn_fd,buf,sizeof(buf),0);
            if(n==0){
                std::printf("[server] conn_fd=%d peer closed\n", conn_fd);
                break;
            }
            if(n<0){
                std::perror("recv");
                break;
            }
            std::printf("[server] conn_fd=%d read %zd bytes\n", conn_fd, n);
            
            ssize_t off=0;
            while(off<n){
                ssize_t w=::send(conn_fd,buf+off,(size_t)(n-off),0);
                if(w<=0){
                    std::perror("send");
                    break;
                }
                off+=w;
            }
        }
        ::close(conn_fd);
        std::printf("[server] conn_fd=%d closed\n", conn_fd);
    }    
}