#!/usr/bin/env bash
# 编译所有源码到 04_归档/bin/，任何一处失败都会报出来。
# 需要：g++（WSL）+ libsqlite3-dev（V9 的源码要链 -lsqlite3）
#
# 用法：bash scripts/build_all.sh

cd "$(dirname "$0")/.." || exit 1

mkdir -p "04_归档/bin"

fail=0
ok=0

for f in 01_参考实现/*.cpp 02_我的手写/*.cpp 05_语法例子/*.cpp; do
    [ -e "$f" ] || continue
    name=$(basename "$f" .cpp)
    out="04_归档/bin/$name"
    err="/tmp/build_${name}.err"

    if g++ -std=c++17 -g -O0 -Wall -pthread "$f" -o "$out" -lsqlite3 2>"$err"; then
        warn=$(wc -l < "$err")
        printf 'OK    %-45s (警告 %s 行)\n' "$f" "$warn"
        ok=$((ok + 1))
    else
        printf 'FAIL  %s\n' "$f"
        head -n 8 "$err" | sed 's/^/        /'
        fail=$((fail + 1))
    fi
done

echo "----------------------------------------"
echo "成功 $ok 个，失败 $fail 个"
echo "产物在：04_归档/bin/"
exit "$fail"