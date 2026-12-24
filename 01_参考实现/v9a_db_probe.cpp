// v9a_db_probe.cpp —— V9 第 2 步（a）：最小验证"C++ 能不能查出库里的一行"
//
// 这是探针，不是最终代码。第 3 步的 Db 层另有文件（v9c_http_db.cpp）。
// 命名沿用 v6a / v6b / v6d 的惯例：v9a = V9 的第 a 个子实验。
//
// 编译：g++ -std=c++17 -g -O0 -Wall v9a_db_probe.cpp -lsqlite3 -o v9a_db_probe
// 运行：./v9a_db_probe ../data/app.db 1
#include <sqlite3.h>
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("用法: ./v9a_db_probe <db路径> <id>\n"); return 1; }

    sqlite3* db = nullptr;
    if (sqlite3_open(argv[1], &db) != SQLITE_OK) {        // ① 打开（不存在会建个 0 字节文件）
        std::printf("open 失败: %s\n", sqlite3_errmsg(db));
        if (db) sqlite3_close(db);
        return 1;
    }

    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT id, name, email FROM user WHERE id = ?";   // ② ? 是占位符
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK) {    // ③ SQL 写错就在这撞
        std::printf("prepare 失败: %s\n", sqlite3_errmsg(db));
        sqlite3_close(db);
        return 1;
    }

    sqlite3_bind_int(st, 1, std::atoi(argv[2]));          // ④ 参数从第 1 个开始数（不是 0）

    while (sqlite3_step(st) == SQLITE_ROW) {              // ⑤ 一行一行取，取完是 SQLITE_DONE
        std::printf("%d | %s | %s\n",
                    sqlite3_column_int(st, 0),
                    (const char*)sqlite3_column_text(st, 1),  // ⑥ 必须转成 char*，见下方注释
                    (const char*)sqlite3_column_text(st, 2));
    }

    sqlite3_finalize(st);                                 // ⑦ 不 finalize 就是泄漏
    sqlite3_close(db);
    return 0;
}

// ⑥ 为什么必须转 (const char*)：
//    sqlite3_column_text 返回 const unsigned char*，
//    直接喂给 printf("%s") 编译器会警告。转一下就行，数据本身不变。