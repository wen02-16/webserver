#!/usr/bin/env bash
# ci_check.sh —— CI 用：按 README 从零建库 → 编译 V9 → 断言四条路由
#
# 用法（仓库根目录）：bash scripts/ci_check.sh
# 断言：状态码 / 字节数 / 响应体 三项都必须与 README 一致。

set -euo pipefail

cd "$(dirname "$0")/.."

echo "== 1. init db =="
bash scripts/init_db.sh

echo "== 2. compile V9 =="
cd 01_参考实现
mkdir -p bin
g++ -std=c++17 -g -O0 -Wall -pthread v9c_http_db.cpp -lsqlite3 -o bin/v9c_http_db

echo "== 3. start server =="
./bin/v9c_http_db ../data/app.db > /tmp/v9_ci.log 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true' EXIT
sleep 0.8

check() {
    local url=$1 want_code=$2 want_bytes=$3 want_body=$4
    local meta
    meta=$(curl -sS -o /tmp/v9_ci_body -w '%{http_code} %{size_download}' "http://127.0.0.1:8080$url")
    local got_code=${meta%% *}
    local got_bytes=${meta##* }
    local got_body
    got_body=$(cat /tmp/v9_ci_body)
    if [ "$got_code" != "$want_code" ] || [ "$got_bytes" != "$want_bytes" ] || [ "$got_body" != "$want_body" ]; then
        echo "FAIL $url: got [$meta] [$got_body], want [$want_code $want_bytes] [$want_body]"
        echo "--- server log ---"
        cat /tmp/v9_ci.log
        exit 1
    fi
    echo "OK   $url -> $want_code, $want_bytes bytes"
}

echo "== 4. assert routes =="
check "/" 200 23 "<h1>hello from V9</h1>"
check "/user?id=1" 200 52 '{"id":1,"name":"liudawen","email":"liu@example.com"}'
check "/user?id=99" 404 26 '{"error":"user not found"}'
check "/nothing" 404 20 '{"error":"no route"}'
echo "all 4 routes OK"
