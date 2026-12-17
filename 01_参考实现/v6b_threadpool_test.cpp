// v6b_threadpool_test.cpp —— V6 第 1 步：线程池单独跑，先不碰服务器
//
// 目的：3 个 worker 线程，5 个任务（每个睡 1 秒）。
//   如果池子是对的 → 5 秒的活被 3 个线程分掉，总耗时 = ceil(5/3) × 1s = 2 秒。
//   如果写错了（比如锁里跑任务）→ 总耗时约 5 秒，等于白干。
//
// 编译：g++ -std=c++17 -g -O0 -Wall -pthread v6b_threadpool_test.cpp -o v6b_threadpool_test
//
// ── 三个角色，对着代码看 ──────────────────────────────────────────────
//   ① 任务队列  tasks_  ：std::queue<std::function<void()>>，主线程往里塞，worker 从里取
//   ② 锁        mtx_    ：队列是好几个线程同时碰的东西，不锁就是数据竞争
//   ③ 条件变量  cv_     ：队列空时 worker 不能空转烧 CPU，要"睡着等"，有人塞了才被叫醒
// ─────────────────────────────────────────────────────────────────────

#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <utility>
#include <vector>

class ThreadPool {
public:
    explicit ThreadPool(int n) {
        for (int i = 0; i < n; ++i) {
            // 每个线程一出生就进 workerLoop，然后卡在 cv_.wait 上睡觉
            workers_.emplace_back([this] { workerLoop(); });
        }
    }

    ~ThreadPool() {
        // ① 先把"该关门了"设上（在锁里改共享变量）
        {
            std::lock_guard<std::mutex> lk(mtx_);
            stop_ = true;
        }
        // ② 叫醒所有睡着的 worker，让它们看到 stop_ 然后退出
        cv_.notify_all();
        // ③ 等它们真的退出了，析构才能安全返回
        for (auto& t : workers_) t.join();
    }

    // 主线程调这个：塞一个任务就走，不关心谁干、什么时候干完
    void submit(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            tasks_.push(std::move(task));
        }  // ← 锁在这里就放了，绝不能包住 task()

        cv_.notify_one();  // 叫醒一个正在等的 worker
    }

private:
    void workerLoop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lk(mtx_);

                // wait 的三个动作：放开锁 → 睡 → 被叫醒后重新拿锁
                // 带谓词版本 = 醒来后自己再确认一遍条件，防"虚假唤醒"
                cv_.wait(lk, [this] { return stop_ || !tasks_.empty(); });

                // 关门了而且没活了 → 这个线程可以退休
                if (stop_ && tasks_.empty()) return;

                task = std::move(tasks_.front());
                tasks_.pop();
            }  // ← 锁在这里放掉

            task();  // ★ 干活必须在锁外面！不然所有线程又变回串行
        }
    }

    std::mutex mtx_;
    std::condition_variable cv_;
    std::queue<std::function<void()>> tasks_;
    std::vector<std::thread> workers_;
    bool stop_ = false;
};

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    auto t0 = std::chrono::steady_clock::now();

    {
        ThreadPool pool(3);  // 3 个 worker

        for (int i = 1; i <= 5; ++i) {
            pool.submit([i] {
                unsigned long tid =
                    std::hash<std::thread::id>{}(std::this_thread::get_id()) % 1000;
                std::printf("任务 %d 开始（线程 %lu）\n", i, tid);
                usleep(1000000);  // 假装干 1 秒
                std::printf("任务 %d 结束（线程 %lu）\n", i, tid);
            });
        }
    }  // ← pool 析构：等 5 个任务全部干完才继续

    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - t0)
                  .count();
    std::printf("总耗时 %lld ms\n", (long long)ms);
    return 0;
}