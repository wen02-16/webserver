# 02_我的手写 —— 手写轨（`ex` 开头）

> 这里的代码是我**合上参考/教程后自己默写、自己推**出来的版本，对应 `01_参考实现/` 的同一版本号。
> 两条轨一一对应，**不是重复文件**：`01_参考实现/` 是参考轨（跟着教程/书），这里是手写轨（我的进度证据）。

## 主线

| 文件 | 对应版本 | 做什么 / 状态 |
|---|---|---|
| `ex01_listen.cpp` | 准备 | 只监听不 `accept` 的小练习 |
| `ex02_my_echo.cpp` | V1 | 阻塞 echo，手写版 |
| `ex03_my_niblock.cpp` | V1.5 | `O_NONBLOCK` 非阻塞轮询，手写版 |
| `ex04_my_epoll.cpp` | V2 | `epoll` 单线程，手写版 |
| `ex05_my_buffer.cpp` | V3a | 读缓冲，手写版 |
| `ex06_my_buffer2.cpp` | V3b | 读写缓冲，手写版 |
| `ex08_my_http.cpp` | V5 | 最小 HTTP，手写版（编译零警告 + 浏览器页面 + 压测跑通） |
| `ex09_my_threadloop.cpp` | V6 第 1 步 | 线程池独立测试：3 个 worker、5 个任务，预期约 2000 ms，带测试用 `main` |
| `ex11_pool.cpp` | V6 | 定稿手写版：Reactor + 线程池 + `eventfd` + `weak_ptr` |
| `ex12_http_db.cpp` | V9 | 手写版：`ex11` + `Db` 层 + `/user?id=` 查询 |

## 草稿（故意留着，编不过）

| 文件 | 说明 |
|---|---|
| `草稿/ex07_my_reactor.cpp` | V4 只写了两行注释；后决定不单独手写 V4，合并进 V6 一起写 |
| `草稿/ex10_pool_unsafe_safe.cpp` | 从不安全版往安全版改的中间稿，成员函数没补齐，编不过；后来重写为 `ex11_pool.cpp` |
| `草稿/README.md` | 草稿区说明：为什么把卡住的版本留下来 |

**没有 `ex07` 成品、也没有 `ex10` 成品**——它们对应的尝试停在草稿区；`scripts/build_all.sh` 不会编 `草稿/`。

## 和 `01_参考实现/` 怎么对应

| 版本 | 参考轨 | 手写轨 |
|---|---|---|
| V1 | `01_参考实现/v1_echo.cpp` | `02_我的手写/ex02_my_echo.cpp` |
| V1.5 | `01_参考实现/v1_noblock.cpp` | `02_我的手写/ex03_my_niblock.cpp` |
| V2 | `01_参考实现/v2_epoll.cpp` | `02_我的手写/ex04_my_epoll.cpp` |
| V3 | `01_参考实现/v3_buffer.cpp` | `02_我的手写/ex05_my_buffer.cpp` / `ex06_my_buffer2.cpp` |
| V4 | `01_参考实现/v4_reactor.cpp` | `草稿/ex07_my_reactor.cpp`（未完成） |
| V5 | `01_参考实现/v5_http.cpp` | `02_我的手写/ex08_my_http.cpp` |
| V6 | `01_参考实现/v6_pool.cpp` | `02_我的手写/ex09_my_threadloop.cpp`（池子测试）/ `ex11_pool.cpp`（定稿） |
| V9 | `01_参考实现/v9c_http_db.cpp` | `02_我的手写/ex12_http_db.cpp` |

编译手写轨：`bash scripts/build_handwritten.sh`（产物放到 `01_参考实现/bin/`，不提交）。
