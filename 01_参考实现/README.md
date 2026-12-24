# 01_参考实现 —— 参考轨（`v` 开头）

> 这一轨是跟着教程/书走出来的**参考版本**和实验脚本，用来对照、定位问题。
> 你自己合上参考默写的版本在 [`02_我的手写/`](../02_我的手写/README.md)（`ex` 开头）。两条轨**一一对应，不是重复上传**。

## 主线版本

| 文件 | 版本 | 做什么 |
|---|---|---|
| `v1_echo.cpp` | V1 | 阻塞 echo：`socket → bind → listen → accept → recv → send` |
| `v1_noblock.cpp` | V1.5 | 加 `O_NONBLOCK`，`EAGAIN` 就继续的非阻塞轮询版 |
| `v2_epoll.cpp` | V2 | 用 `epoll_wait` 同时等多个 fd |
| `v3_buffer.cpp` | V3 | 每条连接一个读缓冲 + 写缓冲 + 按需登记 `EPOLLOUT` |
| `v4_reactor.cpp` | V4 | 拆成 `EventLoop` / `Channel` / `Acceptor` / `Connection` |
| `v5_http.cpp` | V5 | 最小 HTTP：`\r\n\r\n` 定界 + 请求行解析 + 固定响应 |
| `v6_pool.cpp` | V6 | 定稿：Reactor + 3 个 worker 线程池 + `eventfd` + `weak_ptr` |
| `v9c_http_db.cpp` | V9 | 定稿：V6 + `Db` 层 + `/user?id=` 查询（当前最新版） |

## V6 攻坚过程（不是重复版，是当时的步骤）

| 文件 | 步骤 | 做什么 |
|---|---|---|
| `v6a_slow_http.cpp` | 第 0 步 | 塞 1 秒假活，证明单线程串行（1/2/3 秒） |
| `v6b_threadpool_test.cpp` | 第 1 步 | 线程池单独跑：3 线程 5 任务 ≈ 2000 ms |
| `v6c_pool_unsafe.cpp` | 第 2 步 | 故意留洞：worker 直接碰连接对象，压测读到垃圾 fd（反面教材） |
| `v6d_eventfd_test.cpp` | 第 3 步 a | `eventfd` 跨线程唤醒最小验证 |

## V9 过程

| 文件 | 步骤 | 做什么 |
|---|---|---|
| `v9a_db_probe.cpp` | 第 2 步 | 探针：C++ 能不能查出一行并拼成 JSON |
| `v9b_db_class.cpp` | 第 2 步 | 把查询包成 `Db` 类 |
| `v9c_http_db.cpp` | 第 3 步 | V6 + `Db` 接线（V9 定稿） |
| `v9d_ex11_plus_db.cpp` | 对照版 | 以手写 `ex11_pool.cpp` 为基线的 V9，每处改动标了 `★V9-x` |

## 脚本与目录

| 文件 | 做什么 |
|---|---|
| `demo_v1.sh` | 跑 V1 的演示：单客户端能回、两个客户端会卡死 |
| `test_v2.sh` | 跑 V2：两个客户端同时在线，A 不发数据不拖死 B |
| `test_v3.sh` | 跑 V3：半包/粘包与读写缓冲测试 |
| `bin/README.md` | `bin/` 放什么：编译产物（不入库）+ 三份 diff 说明 |
| `bin/v6c_to_v6_pool.diff` | V6 错版 → 定稿的逐行差异 |
| `bin/v6_to_v9c.diff` | V6 → V9 的逐行差异 |
| `bin/ex11_to_v9d.diff` | 手写 `ex11` → V9 的逐行差异 |

编译产物统一放 `bin/` 或 `../04_归档/bin/`，两处都被 `.gitignore` 忽略；**可执行文件不会进仓库**。

对应关系：V1↔`ex02`、V1.5↔`ex03`、V2↔`ex04`、V3↔`ex05`/`ex06`、V4↔`草稿/ex07`、V5↔`ex08`、V6↔`ex09`/`ex11`、V9↔`ex12_http_db`。
