#!/usr/bin/env bash
# test_v3.sh —— 验证 V3：半包能攒、粘包能拆
# 用法：bash ~/webserver/test_v3.sh
set -u
cd "$(dirname "$0")"

pkill -x v3_buffer 2>/dev/null
sleep 0.3
rm -f c1.txt c2.txt

echo "== 1. 编译 =="
g++ -std=c++17 -g -O0 -Wall v3_buffer.cpp -o v3_buffer || exit 1
echo "编译通过"

./v3_buffer > v3.log 2>&1 &
SRV=$!
sleep 0.5

echo
echo "== 2. 半包测试：一个字节一个字节发 hello，最后才发换行 =="
(
  exec 3<>/dev/tcp/127.0.0.1/8080
  for ch in h e l l o; do printf '%s' "$ch" >&3; sleep 0.2; done
  printf '\n' >&3
  timeout 2 head -c 6 <&3 > c1.txt
) &
C1=$!
sleep 2.5
echo "   服务端前面收到了 5 次 1 字节（半包），最后一次才拼出整条"
echo "   客户端收到： [$(cat c1.txt 2>/dev/null)]"

echo
echo "== 3. 粘包测试：一次发出两行 aa / bb =="
(
  exec 4<>/dev/tcp/127.0.0.1/8080
  printf 'aa\nbb\n' >&4
  timeout 2 head -c 6 <&4 > c2.txt
) &
C2=$!
sleep 1.5
echo "   客户端收到： [$(cat c2.txt 2>/dev/null)]"

echo
echo "== 4. 半个消息不发完：只发 xxxx 不换行 =="
(
  exec 5<>/dev/tcp/127.0.0.1/8080
  printf 'xxxx' >&5
  timeout 1.5 head -c 4 <&5 > c3.txt
) &
C3=$!
sleep 2
echo "   客户端收到： [$(cat c3.txt 2>/dev/null)]  ← 应该是空的，因为没换行就没算一条消息"

echo
echo "== 5. 服务端日志 =="
cat v3.log

kill $C1 $C2 $C3 2>/dev/null
wait $C1 $C2 $C3 2>/dev/null
kill $SRV 2>/dev/null
wait $SRV 2>/dev/null
echo
echo "== 收尾 =="