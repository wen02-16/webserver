#!/usr/bin/env bash
# init_db.sh —— 创建本地演示库 data/app.db（只在文件不存在时创建）
#
# 用法：bash scripts/init_db.sh
# 需要：sqlite3 命令行（WSL：sudo apt install -y sqlite3）
#
# 建的表：user / event，外加索引 idx_user_name。
# 初始 3 行用户：1 liudawen / 2 zhangsan / 3 lisi
# 10 万行索引实验怎么灌数据，见 03_文档/08_V9-每步记录.md。

set -u

cd "$(dirname "$0")/.." || exit 1

DB="data/app.db"
if [ -e "$DB" ]; then
    echo "$DB 已存在，不覆盖（脚本只负责首次创建）。"
    exit 0
fi

mkdir -p data
sqlite3 "$DB" <<'SQL'
CREATE TABLE user(
  id    INTEGER PRIMARY KEY,
  name  TEXT NOT NULL,
  email TEXT UNIQUE
);
CREATE TABLE event(
  id      INTEGER PRIMARY KEY,
  user_id INTEGER NOT NULL REFERENCES user(id),
  action  TEXT NOT NULL,
  ts      TEXT NOT NULL DEFAULT (datetime('now'))
);
INSERT INTO user(id, name, email) VALUES
  (1, 'liudawen', 'liu@example.com'),
  (2, 'zhangsan', 'zhang@example.com'),
  (3, 'lisi',     'li@example.com');
CREATE INDEX idx_user_name ON user(name);
SQL

echo "已创建 $DB："
sqlite3 "$DB" "SELECT id, name, email FROM user;"
