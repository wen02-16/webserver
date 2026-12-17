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
      explicit ThreadPool(int n){
        for(int i=0;i<n;i++){
            workers_.emplace_back([this]{workerLoop();});
        }
      }    
      ~ThreadPool(){
        {
            std::lock_guard<std::mutex> lk(mtx_);
            stop_=true;
        }
        cv_.notify_all();
        for(auto& t:workers_) t.join();
      }

      void submit(std::function<void()> task){
        {
            std::lock_guard<std::mutex> lk(mtx_);
            tasks_.push(std::move(task));
        }
        cv_.notify_one();
      }

private:
      void workerLoop(){
        for(;;){
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk,[this]{return stop_ || !tasks_.empty();});
                if(stop_ &&tasks_.empty()) return;
                task=std::move(tasks_.front());
                tasks_.pop();
            }
            task();
        }
      }
      
      std::mutex mtx_;
      std::condition_variable cv_;
      std::queue<std::function<void()>> tasks_;
      std::vector<std::thread> workers_;
      bool stop_=false;
};

// ── 测试用的 main（原文件只写了线程池本身，没有 main，编译会报 undefined reference to `main`）──
// 3 个 worker、5 个任务、每个 1 秒 → 预期总耗时 ≈ 2000 ms（ceil(5/3) × 1s）
int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);

    auto t0=std::chrono::steady_clock::now();
    {
        ThreadPool pool(3);
        for(int i=1;i<=5;i++){
            pool.submit([i]{
                std::printf("任务 %d 开始\n",i);
                usleep(1000000);
                std::printf("任务 %d 结束\n",i);
            });
        }
    }   // pool 析构：join，等 5 个任务全部跑完

    auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now()-t0).count();
    std::printf("总耗时 %lld ms（3 线程 5 任务，预期约 2000）\n",(long long)ms);
    return 0;
}