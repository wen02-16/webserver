#!/usr/bin/env bash
set -u
DB=/mnt/d/DSH_teach_me/webserver/data/app.db

echo "--- user 总行数 ---"
sqlite3 "$DB" "SELECT count(*) FROM user;"

echo "--- id=99 是谁 ---"
sqlite3 "$DB" "SELECT id,name FROM user WHERE id=99;"

echo "--- id=1 现在叫什么 ---"
sqlite3 "$DB" "SELECT id,name FROM user WHERE id=1;"

echo "--- 把 id=1 名字改回 liudawen ---"
sqlite3 "$DB" "UPDATE user SET name='liudawen' WHERE id=1;"
sqlite3 "$DB" "SELECT id,name FROM user WHERE id=1;"