# 这个目录放什么

**非源码的东西全在这**（2026-12 整理）。上一层 `01_参考实现/` 只留 `.cpp`、`.sh` 和说明文件，是纯源码区。

| 文件名 | 是什么 | 怎么来的 |
|---|---|---|
| `v6_pool` | V6 定稿的可执行文件 | `g++ ... v6_pool.cpp -o bin/v6_pool` |
| `v9a_db_probe` | 探针（查一行） | `-o bin/v9a_db_probe` |
| `v9b_db_class` | Db 类独立版 | `-o bin/v9b_db_class` |
| `v9c_http_db` | 接线版（V9 定稿） | `-o bin/v9c_http_db -lsqlite3` |
| `v6c_to_v6_pool.diff` | V6 错版 → 定稿的逐行差异 | `git diff --no-index` |
| `v6_to_v9c.diff` | V6 → V9 的逐行差异（以 v6_pool 为基线） | `git diff --no-index` |
| `ex11_to_v9d.diff` | **你的 ex11 → V9 的逐行差异（232 行，9 个 hunk）** | `git diff --no-index` |
| `v9d_ex11_plus_db` | **以 ex11 为基线的 V9 版**（编译后才有） | `-o bin/v9d_ex11_plus_db -lsqlite3` |

## 编出来的东西要丢进 bin（命令改了）

**手动编译都加 `-o bin/xxx`**，产物就不会混进源码区（`scripts/build_all.sh` 是批量编译，例外：它统一输出到 `04_归档/bin/`）：

```bash
cd ~/webserver/01_参考实现

# 探针
g++ -std=c++17 -g -O0 -Wall v9a_db_probe.cpp -lsqlite3 -o bin/v9a_db_probe

# Db 类
g++ -std=c++17 -g -O0 -Wall v9b_db_class.cpp -lsqlite3 -o bin/v9b_db_class

# 接线版（V9 定稿）
g++ -std=c++17 -g -O0 -Wall -pthread v9c_http_db.cpp -lsqlite3 -o bin/v9c_http_db
```

**运行**（注意 `bin/` 前缀，`../data/app.db` 不变，因为工作目录还是 `01_参考实现/`）：

```bash
./bin/v9a_db_probe ../data/app.db 1
./bin/v9c_http_db ../data/app.db
```

## 为什么 diff 也放这

它不是源码，但也不是文档——它是**改动的机器记录**，`less bin/v6_to_v9c.diff` 能一屏屏看。
人读版的对照表在 `03_文档/09_V9-改动对照.md`。

## 手写的东西不在这

`02_我的手写/` 才是你写的地方。这里全部是参考实现 + 产物。