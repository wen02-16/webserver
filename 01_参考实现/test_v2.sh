#!/usr/bin/env bash
# test_v2.sh —— V2 过线测试：两个客户端同时在线，A 卡住不拖死 B
# 用法：bash ~/webserver/test_v2.sh
# 说明：两个"客户端"都用 bash 的 /dev/tcp 手搓，不用 nc —— nc 半关闭后不肯退出，会把结论搅浑
set -u
cd "$(dirname "$0")"

pkill -x v2_epoll 2>/dev/null
sleep 0.3
rm -f b_out.txt

echo "== 1. 编译 =="
g++ -std=c++17 -g -O0 -Wall v2_epoll.cpp -o v2_epoll || exit 1
echo "编译通过"

./v2_epoll > v2.log 2>&1 &
SRV=$!
sleep 0.5

echo
echo "== 2. 客户端 A：连上，一个字都不发，保持 6 秒（模拟卡住的客户端）=="
( exec 3<>/dev/tcp/127.0.0.1/8080; sleep 6 ) &
A=$!
sleep 0.6

echo "== 3. 客户端 B：连上、发 hello，把收到的 6 个字节存到 b_out.txt =="
( exec 4<>/dev/tcp/127.0.0.1/8080
  printf 'hello\n' >&4
  timeout 2 head -c 6 <&4 > b_out.txt
  sleep 4 ) &
B=$!
sleep 1

echo "   B 收到： [$(cat b_out.txt 2>/dev/null)]"

echo
echo "== 4. 服务端 CPU（该是 0.0，状态 S —— 睡着，不是空转）=="
top -bn1 -p "$SRV" | tail -2

echo
echo "== 5. 内核视角（A、B 两条连接此刻都该在）=="
ss -tn | grep 8080

echo
echo "== 6. 服务端日志 =="
cat v2.log

kill $A $B 2>/dev/null
wait $A $B 2>/dev/null
kill $SRV 2>/dev/null
wait $SRV 2>/dev/null
echo
echo "== 收尾完成 =="