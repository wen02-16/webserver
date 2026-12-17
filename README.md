# C++ Web Server（V1 → V6 迭代）

一个从零手写的 Linux Web 服务器，1000 行以内，对标 nginx 的最小骨架。

**不是 nginx 竞品，是把"一台服务器怎么用很少的线程扛住很多连接"这件事，亲手走一遍。**

---

## 它现在能做什么

```bash
$ curl -i http://127.0.0.1:8080/
HTTP/1.1 200 OK
Content-Type: text/html; charset=utf-8
Content-Length: 23

<h1>hello from V5</h1>
```

- 单线程 Reactor（`epoll` + 非阻塞 fd）
- 读写缓冲区（处理半包 / 粘包 / `send` 部分写）
- 最小 HTTP 解析（`\r\n\r\n` 定界 + 请求行解析）
- 线程池（3 个 worker + `eventfd` 跨线程唤醒）
- 压测：10 个并发连接 30 秒不崩

---

## 六版迭代：每一版只修一个病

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

---

## 关键设计取舍（面试会问）

### 为什么 worker 不直接操作连接对象

第一版是这么写的：worker 拿 `Connection*`，直接改 `out_` 再 `send`。

压测时崩了——日志里出现：

```
[conn fd=-1144139595] 方法=GET
```

`fd` 本来是 5、6、7 这种小整数，现在打印出十几亿。**这就是 use-after-free：主线程 `reapClosed()` 已经把连接删了，worker 还在读它。**

修法（V6 定稿）：

```
worker 只算字符串 → 结果通过 weak_ptr + runInLoop 交回主线程 → 主线程 lock() 确认对象还在才写
```

**跨线程不共享对象，只传消息。**

### 为什么用 `eventfd`

主线程要同时等两件事：客户端的 IO 事件，和 worker 交回来的结果。

但**一个线程只能睡在一种等待机制上**。网络事件本来就在 `epoll` 里，所以只能把"worker 交活"也变成一个 fd —— 这就是 `eventfd`。

worker 往里写 8 字节，`epoll_wait` 立刻返回。

### 为什么连接对象用 `shared_ptr` 而不是 `unique_ptr`

**不是为了共享所有权，是为了能发出 `weak_ptr`。**

worker 要判断"这条连接还在不在"，但它不能持有 `shared_ptr` —— 持有就会把连接吊住，主线程删不掉。

---

## 目录结构

```
01_参考实现/    跟着教程/书走出来的版本（v1 ~ v6_pool.cpp），每一版对应一个病
02_我的手写/    合上参考自己默写的版本（ex01 ~ ex11）；草稿/ 里是编不过的中间稿
03_文档/        六块规格书、命令卡片、答疑台账、目录导航
04_归档/        实验截图和日志（V5_browser.png / V6_10conn*.png）
05_语法例子/    每个语法点的最小可跑例子（智能指针 / lambda / 线程池）
scripts/        一键编译所有源码
```

---

## 编译运行

一条命令编全部（产物统一放 `04_归档/bin/`）：

```bash
bash scripts/build_all.sh
```

单独编某一版：

```bash
cd 01_参考实现
g++ -std=c++17 -g -O0 -Wall -pthread v6_pool.cpp -o v6_pool
./v6_pool

# 另开窗口
curl -i http://127.0.0.1:8080/
```

实验前清场：

```bash
pkill -x v6_pool; sleep 0.3; ss -ltn | grep 8080
```

---

## 还没做的

- 静态文件服务（按路径读磁盘）
- SQLite 接入（`GET /user?id=1`）
- 日志分级 + 落盘
- 超时踢连接、背压控制
- HTTP/1.1 管线化的响应顺序（现在多请求粘在一起时，响应顺序不确定）

---

## 学到的东西

这个项目的价值不在"写了个服务器"，在于：

- **每一版都能跑，每一步都有实测数字**（不是照着教程抄）
- **踩过的坑都记下来了**：TIME_WAIT、`EAGAIN` 两侧含义不同、`epoll` LT 模式必须摘 `EPOLLOUT`、fd 复用导致 `send` 错人
- **知道自己哪里不会**：V4 能读懂但写不出，所以合并进 V6 一起写