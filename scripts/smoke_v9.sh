#!/usr/bin/env bash
# smoke_v9.sh —— 冒烟测试：起 01_参考实现/bin/v9c_http_db，打四条请求
#
# 用法（仓库根目录）：bash scripts/smoke_v9.sh
# 前提：已按 README 建好 data/app.db 并编出 01_参考实现/bin/v9c_http_db

set -u

cd "$(dirname "$0")/../01_参考实现" || exit 1

if ss -ltn 2>/dev/null | grep -q ':8080'; then
    echo "8080 已被占用，先停掉占用者再跑："
    ss -ltnp 2>/dev/null | grep ':8080'
    exit 0
fi

if [ ! -x ./bin/v9c_http_db ]; then
    echo "找不到 ./bin/v9c_http_db，先编译："
    echo "  g++ -std=c++17 -g -O0 -Wall -pthread v9c_http_db.cpp -lsqlite3 -o bin/v9c_http_db"
    exit 1
fi

if [ ! -f ../data/app.db ]; then
    echo "找不到 ../data/app.db，先在仓库根目录跑：bash scripts/init_db.sh"
    exit 1
fi

./bin/v9c_http_db ../data/app.db > /tmp/v9_smoke.log 2>&1 &
pid=$!
sleep 0.7

echo "--- 8080 是谁在听 ---"
ss -ltnp 2>/dev/null | grep ':8080' || echo "(没人听？启动失败)"
echo

echo "--- 四条路由 ---"
for u in '' 'user?id=1' 'user?id=99' 'nothing'; do
    printf '/%-14s ' "$u"
    curl -s -o /tmp/v9_smoke_body -w 'HTTP %{http_code}, %{size_download} bytes: ' "http://127.0.0.1:8080/$u"
    cat /tmp/v9_smoke_body
    echo
done

echo
echo "--- 服务端日志 ---"
sleep 0.2
kill "$pid" 2>/dev/null
wait "$pid" 2>/dev/null
cat /tmp/v9_smoke.log
