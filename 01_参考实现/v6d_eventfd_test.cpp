// v6d_eventfd_test.cpp —— V6 第 3 步 (a)：跨线程"叫醒主线程"的最小验证
//
// 问题：worker 线程干完活，要把结果交回主线程，可是主线程正睡在 epoll_wait 里。
//       怎么叫醒它？—— eventfd，一个"能从别的线程往里写一个数"的 fd。
//
// 三个动作：
//   1. eventfd(0, 0) 造一个计数器 fd
//   2. 把它挂进 epoll（跟普通 fd 一样，就绪事件是 EPOLLIN）
//   3. 谁想叫醒主线程，就往它写一个 uint64_t；主线程醒来读走，计数归零
//
// 注意：读完必须把计数读走。不读的话 epoll 会一直报"它可读"（水平触发），
//       主线程会陷入死循环空转 —— 跟 V3b 里不摘 EPOLLOUT 是同一个毛病。
//
// 编译：g++ -std=c++17 -g -O0 -Wall -pthread v6d_eventfd_test.cpp -o v6d_eventfd_test

#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <thread>

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    // 1. 造 eventfd：初始值 0，不用 EFD_NONBLOCK（这里就用阻塞读写）
    int efd = ::eventfd(0, 0);
    if (efd < 0) { std::perror("eventfd"); return 1; }

    // 2. 挂进 epoll
    int ep = ::epoll_create1(0);
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = efd;
    ::epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev);

    // 3. 一个 worker 线程，1 秒后往 eventfd 写一个 1
    std::thread worker([efd] {
        std::printf("[worker] 我先睡 1 秒，模拟干活\n");
        usleep(1000000);
        uint64_t one = 1;
        ::write(efd, &one, sizeof(one));   // ★ 这一下就是"叫醒主线程"
        std::printf("[worker] 已往 eventfd 写了 1，主线程该醒了\n");
    });

    std::printf("[main] 睡在 epoll_wait 上，等 eventfd 变可读\n");

    epoll_event out[4];
    int n = ::epoll_wait(ep, out, 4, -1);
    std::printf("[main] 被唤醒，n=%d\n", n);

    for (int i = 0; i < n; ++i) {
        if (out[i].data.fd == efd) {
            uint64_t v = 0;
            ::read(efd, &v, sizeof(v));    // ★ 必须读走，否则会一直醒
            std::printf("[main] 读到计数 %llu，事件处理完毕\n", (unsigned long long)v);
        }
    }

    worker.join();
    ::close(efd);
    ::close(ep);
    std::printf("[main] 正常退出\n");
    return 0;
}