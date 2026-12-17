#!/usr/bin/env bash
# demo_v1.sh —— 自动演示 v1_echo 的两个卡点（不用你手敲三个终端）
# 用法：bash ~/webserver/demo_v1.sh
set -u
cd "$(dirname "$0")"

echo "== 1. 编译 =="
g++ -std=c++17 -g -O0 -Wall v1_echo.cpp -o v1_echo || exit 1
echo "编译通过：$(stat -c %s v1_echo) bytes"

echo
echo "== 2. 起服务（后台，日志写 v1.log）=="
./v1_echo > v1.log 2>&1 &
SRV=$!
sleep 0.3
head -1 v1.log

echo
echo "== 3. 单个客户端：敲什么回什么 =="
printf 'hello\n' | timeout 3 nc 127.0.0.1 8080
echo "--- 服务端日志 ---"
tail -4 v1.log

echo
echo "== 4. 两个客户端：A 连上但一个字不发，B 发 hello =="
( exec 3<>/dev/tcp/127.0.0.1/8080; sleep 5 ) &
A=$!
sleep 0.5
echo "A 已连上、保持沉默（这是那个'卡住'的客户端）"
echo "--- B 发 hello，最多等 3 秒 ---"
if printf 'hello\n' | timeout 3 nc 127.0.0.1 8080; then
    echo "B 收到了回显"
else
    echo ">>> B 超时，一个字节都没收到 —— 这就是 V1 的病 <<<"
fi

echo "--- 服务端日志（看它停在哪个 fd 上）---"
tail -5 v1.log

kill $A 2>/dev/null
wait $A 2>/dev/null
kill $SRV 2>/dev/null
wait $SRV 2>/dev/null

echo
echo "== 5. 收尾 =="
ss -ltn 2>/dev/null | grep -q ':8080' && echo "8080 还占着（异常）" || echo "8080 已释放"