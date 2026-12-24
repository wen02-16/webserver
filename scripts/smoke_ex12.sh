#!/usr/bin/env bash
# smoke_ex12.sh —— 冒烟测试：起你自己的 ex12_http_db，打四条请求
# 用法：bash ~/webserver/scripts/smoke_ex12.sh
set -u

cd "$(dirname "$0")/../01_参考实现" || exit 1

if ss -ltn 2>/dev/null | grep -q ':8080'; then
    echo "8080 已被占用，先停掉占用者再跑："
    ss -ltnp 2>/dev/null | grep ':8080'
    exit 0
fi

if [ ! -x ./bin/ex12_http_db ]; then
    echo "找不到 ./bin/ex12_http_db，先跑 bash scripts/build_handwritten.sh"
    exit 1
fi

./bin/ex12_http_db ../data/app.db > /tmp/ex12.log 2>&1 &
pid=$!
sleep 0.7

echo "--- 8080 是谁在听 ---"
ss -ltnp 2>/dev/null | grep ':8080' || echo "(没人听？启动失败)"
echo

echo "--- /user?id=1 的完整响应 ---"
curl -s -i 'http://127.0.0.1:8080/user?id=1' | head -6
echo

echo "--- 四条路由的状态码 ---"
for u in 'user?id=1' 'user?id=99' 'nothing' ''; do
    code=$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:8080/$u")
    printf '%-16s %s\n' "/$u" "$code"
done

echo
echo "--- 服务端日志 ---"
sleep 0.2
kill "$pid" 2>/dev/null
wait "$pid" 2>/dev/null
cat /tmp/ex12.log