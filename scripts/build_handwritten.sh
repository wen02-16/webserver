#!/usr/bin/env bash
# build_handwritten.sh —— 一键编译「02_我的手写/」下所有 .cpp 到 01_参考实现/bin/
#
# 用法：
#   bash ~/webserver/scripts/build_handwritten.sh
#
# 特点：
#   - 每个 .cpp 单独编，一个失败不影响其它（正在写的骨架也能跑这一趟）
#   - 有警告但编过的，会告诉你警告存在哪个文件里
#   - 产物统一进 01_参考实现/bin/，不污染源码目录

set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/02_我的手写"
OUT="$ROOT/01_参考实现/bin"
ERRDIR="/tmp/ex_build_err"

mkdir -p "$OUT" "$ERRDIR"

ok=0; warn=0; fail=0
printf '%-30s %s\n' "源文件" "结果"
printf '%s\n' "------------------------------------------------------------"

for f in "$SRC"/*.cpp "$SRC"/草稿/*.cpp; do
    [ -e "$f" ] || continue
    name="$(basename "$f" .cpp)"
    err="$ERRDIR/$name.txt"

    if g++ -std=c++17 -g -O0 -Wall -pthread "$f" -lsqlite3 -o "$OUT/$name" 2>"$err"; then
        if [ -s "$err" ]; then
            printf '%-30s %s\n' "$name" "OK（有警告，见 $err）"
            warn=$((warn+1))
        else
            printf '%-30s %s\n' "$name" "OK  → bin/$name"
            ok=$((ok+1))
        fi
    else
        printf '%-30s %s\n' "$name" "FAIL（看 $err）"
        fail=$((fail+1))
    fi
done

printf '%s\n' "------------------------------------------------------------"
printf '干净通过 %d 个 ｜ 有警告 %d 个 ｜ 失败 %d 个\n' "$ok" "$warn" "$fail"
echo
echo "产物都在：$OUT"
echo "失败的第一条错误： cat $ERRDIR/<文件名>.txt | head -5"