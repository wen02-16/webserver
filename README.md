# C++ Web Server（V1 → V9 迭代）

[![CI](https://github.com/wen02-16/webserver/actions/workflows/ci.yml/badge.svg)](https://github.com/wen02-16/webserver/actions/workflows/ci.yml)

一个从零手写的 Linux Web 服务器：从阻塞 `echo` 起步，一路迭代到 **epoll Reactor + 线程池 + 最小 HTTP + SQLite 查询**。

**参考 nginx ，是把"一台服务器怎么用很少的线程扛住很多连接"这件事，亲手走一遍。**

最新发布：[V9 — SQLite 查询版](https://github.com/wen02-16/webserver/releases/tag/v9)

---

## 它现在能做什么

```bash
$ curl -i 'http://127.0.0.1:8080/user?id=1'
HTTP/1.1 200 OK
Content-Type: application/json
Content-Length: 52

{"id":1,"name":"liudawen","email":"liu@example.com"}
```

- 单线程 Reactor（`epoll` LT + 非阻塞 fd）
- 读写缓冲区（处理半包 / 粘包 / `send` 部分写）
- 最小 HTTP 解析（`\r\n\r\n` 定界 + 请求行解析）
- 线程池（3 个 worker + `eventfd` 跨线程唤醒）
- SQLite 接入（`prepare` / `bind` / `step`，参数化查询防注入）
- 路由：`/`、`/user?id=1`、未知路径 404、查不到用户 404、库出错 500

---

## 快速开始（3 分钟，WSL2 Ubuntu）

环境：**WSL2 Ubuntu-22.04 + g++ 11.4 + sqlite3 3.37.2**。Windows 侧 MinGW g++ 8.1 没有 `<sys/epoll.h>`，编不过，必须在 WSL 里跑。

```bash
# 1) 依赖（只需要一次）
sudo apt update && sudo apt install -y g++ sqlite3 libsqlite3-dev

# 2) 建演示库（只创建一次；已有 data/app.db 会直接跳过）
bash scripts/init_db.sh

# 3) 编译 V9（产物放 bin/，不混进源码区）
cd 01_参考实现
g++ -std=c++17 -g -O0 -Wall -pthread v9c_http_db.cpp -lsqlite3 -o bin/v9c_http_db

# 4) 启动（默认读 ../data/app.db，也可以显式传路径）
./bin/v9c_http_db ../data/app.db
```

在**仓库根目录**再开一个 WSL 终端验证：

```bash
curl -i 'http://127.0.0.1:8080/'
curl -i 'http://127.0.0.1:8080/user?id=1'
curl -i 'http://127.0.0.1:8080/user?id=99'
curl -i 'http://127.0.0.1:8080/nothing'
```

预期结果（建库后 `user` 表只有 3 行）：

| 请求 | 状态码 | 响应体 |
|---|---|---|
| `/` | `200 OK` | `<h1>hello from V9</h1>`（23 字节） |
| `/user?id=1` | `200 OK` | `{"id":1,"name":"liudawen","email":"liu@example.com"}`（52 字节） |
| `/user?id=99` | `404 Not Found` | `{"error":"user not found"}`（26 字节） |
| `/nothing` | `404 Not Found` | `{"error":"no route"}`（20 字节） |

> 两种 404 是故意分开的：**路由不存在** 和 **用户不存在** 状态码一样、解释不同，排错时一眼能分。
> 如果在本地灌过 10 万行索引实验数据，`id=99` 会真实存在，返回 200 而不是 404。

也可以让脚本一次跑完上面四条路由（会自己起停服务）：

```bash
bash scripts/smoke_v9.sh
```

一键编译全部版本（产物在 `04_归档/bin/`，忽略，不提交）：

```bash
bash scripts/build_all.sh
```

---

## 版本演进：每一版只修一个病

| 版本 | 一句话 | 修掉的病 | 实测证据 |
|---|---|---|---|
| **V1** | `socket → bind → listen → accept → recv → send` | 端口能占、字节能收 | 两个客户端不能同时连 |
| **V1.5** | 加 `O_NONBLOCK`，`EAGAIN` 就继续 | 把"卡住"和"没数据"分开 | 13 秒空转 2300 万次 |
| **V2** | `epoll_wait` 返回谁处理谁 | 一个线程看住 N 个 fd | CPU 0.0%，4 条连接同时在线 |
| **V3a** | 每条连接一个 `in_` 缓冲 | 半包能攒、粘包能拆 | 日志：切出 3 字节，剩 3 → 剩 0 |
| **V3b** | 加 `out_` + 按需登记 `EPOLLOUT` | `send` 部分写不丢 | 2MB 响应完整送达 |
| **V4** | 拆成 `EventLoop` / `Channel` / `Acceptor` / `Connection` | 200 行 main 讲不清"谁调谁" | 能指着代码说清事件从哪来 |
| **V5** | `\r\n\r\n` 定界 + 请求行解析 + 造响应 | 只会 echo，不会 HTTP | 浏览器打开能看到页面 |
| **V6** | 线程池 + `eventfd` | 慢活占住唯一的 IO 线程 | 3 个慢请求从 1/2/3 秒变成 1/1/1 秒 |
| **V9** | 加 `Db` 层，`/user?id=` 查 SQLite | 页面是写死的，不会碰数据库 | 10 万行索引实测 `0.338 s → <1 ms` |

> 编号从 V6 跳到 V9，是沿用学习笔记里的版本号；中间没有 V7/V8。

---

## 关键设计取舍

### 为什么 worker 不直接操作连接对象

第一版是这么写的：worker 拿 `Connection*`，直接改 `out_` 再 `send`。

压测时崩了——日志里出现：

```
[conn fd=-1144139595] 方法=GET
```

`fd` 本来是 5、6、7 这种小整数，现在打印出十几亿。**这就是 use-after-free：主线程 `reapClosed()` 已经把连接删了，worker 还在读它。**

修法（V6 起沿用）：

```
worker 只算字符串 → 结果通过 weak_ptr + runInLoop 交回主线程 → 主线程 lock() 确认对象还在才写
```

**跨线程不共享对象，只传消息。**

### 为什么用 `eventfd`

主线程要同时等两件事：客户端的 IO 事件，和 worker 交回来的结果。

但**一个线程只能睡在一种等待机制上**。网络事件本来就在 `epoll` 里，所以只能把"worker 交活"也变成一个 fd——这就是 `eventfd`。worker 往里写 8 字节，`epoll_wait` 立刻返回。

### 为什么连接对象用 `shared_ptr` 而不是 `unique_ptr`

**不是为了共享所有权，是为了能发出 `weak_ptr`。**

worker 要判断"这条连接还在不在"，但它不能持有 `shared_ptr`——持有就会把连接吊住，主线程删不掉。

### 为什么数据库句柄放在 `main` 里

库是**整个进程**的资源，不是单条连接的。放 `Connection` 里，每条连接都 open/close 一次库，慢且浪费。`main` 造一个 `Db`，`HttpServer → Connection → worker lambda` 四层全是借用 `Db*`，而且 `Db` 必须比 `server` 先声明（后析构）。

### 为什么 SQL 用 `?` 占位符

```cpp
sqlite3_prepare_v2(db_, "SELECT id,name,email FROM user WHERE id = ?", -1, &st, nullptr);
sqlite3_bind_int(st, 1, id);
```

`?id=1` 直接拼 SQL 会被注入（`?id=1 or 1=1`），引号还会把语句拼崩。`prepare` + `bind` 让值只能当值。

---

## 目录结构

```
01_参考实现/    参考轨（v 开头）：v1 ~ v6、v9a ~ v9d + 测试脚本；文件地图见 01_参考实现/README.md
02_我的手写/    手写轨（ex 开头）：ex01 ~ ex12，和参考轨逐版对应；见 02_我的手写/README.md；草稿/ 里是编不过的中间稿
03_文档/        总览、命令卡片、规格书、V9 交接/数据库/每步记录/改动对照/阅读导读/全链路
04_归档/        实验截图（V5_browser.png / V6_10conn*.png）；原始日志保留在本地，不入库
scripts/        build_all.sh 批量编译 / build_handwritten.sh 手写版编译 / init_db.sh 建演示库 / smoke_v9.sh 冒烟 / smoke_ex12.sh 手写版冒烟 / ci_check.sh CI 断言
data/           本地 app.db（不提交，init_db.sh 重建）
```

**两条源码轨不是重复文件**：`01_参考实现/` 是跟着教程/书走出来的参考轨（`v` 开头），`02_我的手写/` 是我合上参考自己默写的版本（`ex` 开头），同名版本一一对应：V1↔`ex02`、V2↔`ex04`、V3↔`ex05`/`ex06`、V4↔`草稿/ex07`、V5↔`ex08`、V6↔`ex09`/`ex11`、V9↔`ex12_http_db`。每个文件干什么见两个目录各自的 README。

编译产物统一进被忽略的目录（`01_参考实现/bin/` 或 `04_归档/bin/`），不进仓库。

---

## V9 文档（想看懂代码看这几份）

- [03_文档/09_V9-改动对照.md](03_文档/09_V9-改动对照.md)：V6 → V9 逐处改动表
- [03_文档/10_V9-阅读导读.md](03_文档/10_V9-阅读导读.md)：对照阅读 V9 源码
- [03_文档/11_V9全链路.md](03_文档/11_V9全链路.md)：从 `main` 第一行到 Ctrl-C 的调用链
- [03_文档/07_数据库-V9.md](03_文档/07_数据库-V9.md)：SQLite / 索引 / 事务学习笔记
- [03_文档/08_V9-每步记录.md](03_文档/08_V9-每步记录.md)：每一步的真实命令与输出

---

## 已知限制（没做的就是没做）

- SQLite **多 worker 共享一个句柄**：读可并发，写会撞锁，第二个写的人拿 `SQLITE_BUSY`，现在靠返回 500 兜住；**没有 `busy_timeout`、没有重试、没有连接池**
- 静态文件服务（按路径读磁盘）、日志分级与落盘未做
- 超时踢连接、背压控制未做
- 未处理 `SIGPIPE`（对端关了还 `send`）
- HTTP 只解析请求行，头全忽略、body 不定长
- 多请求粘一起时响应顺序不确定
- `valgrind` 未实跑

---

## 验收截图

**V5：浏览器打开 `127.0.0.1:8080` 看到页面**

![V5 浏览器验证](04_归档/V5_browser.png)

**V6：10 个并发连接压测，`ss` 显示 20 条 ESTAB（10 条连接 × 两端）**

![V6 10 连接压测](04_归档/V6_10conn.png)

---

## 实测证据

| 实验 | 结果 | 记录在哪 |
|---|---|---|
| V2 两个客户端，A 连上不发数据 | B 立刻收到 echo，A 不拖死 B | 03_文档/00_总览.md |
| V6 10 连接压测 30 秒 | 不崩，截图在 04_归档/ | 04_归档/V6_10conn*.png |
| V6 3 个慢请求 1/2/3 秒 | 线程池后变成约 1/1/1 秒 | `v6a_slow_http.cpp`（串行）与 `v6_pool.cpp`（并行） |
| V9 10 万行 `WHERE name=?` | 无索引 `SCAN` 0.338 s；建索引后 `SEARCH ... USING INDEX` < 1 ms | 03_文档/07_数据库-V9.md、08_V9-每步记录.md |
| V9 四条路由 | 200 / 200 / 404 / 404，字节数 23 / 52 / 26 / 20 | 03_文档/08_V9-每步记录.md |

---

## 学到的东西

这个项目的价值不在"写了个服务器"，在于：

- **每一版都能跑，每一步都有实测数字**（不是照着教程抄）
- **踩过的坑都记下来了**：TIME_WAIT、`EAGAIN` 两侧含义不同、`epoll` LT 模式必须摘 `EPOLLOUT`、fd 复用导致 `send` 错人、worker 拿裸指针导致 use-after-free
- **知道自己哪里不会**：V4 能读懂但写不出，所以合并进 V6 一起写；V9 的并发写库局限写在上面了
