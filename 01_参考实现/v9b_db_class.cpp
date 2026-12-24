// v9b_db_class.cpp —— V9 第 3 步（a）：把"查一个用户"包成一个类
//
// 为什么先单独跑：Db 类和"接进 worker 线程"是两个独立的失败源。
// 混着写，报错分不清是谁的错（V4 的教训）。
//
// 编译：g++ -std=c++17 -g -O0 -Wall v9b_db_class.cpp -lsqlite3 -o v9b_db_class
// 运行：./v9b_db_class ../data/app.db 1
//
// 你要读的只有 findUser 那 20 行，其余是壳。
#include <sqlite3.h>
#include <cstdio>
#include <cstdlib>
#include <string>

class Db {
public:
    explicit Db(const char* path) {
        if (sqlite3_open(path, &db_) != SQLITE_OK) {
            err_ = std::string("open: ") + (db_ ? sqlite3_errmsg(db_) : "no handle");
            if (db_) { sqlite3_close(db_); db_ = nullptr; }
        }
    }

    ~Db() {
        if (db_) sqlite3_close(db_);        // RAII：谁 open 谁 close
    }

    // ★ 句柄不能复制。复制 = 两个对象管同一个 sqlite3*，
    //   析构时各 close 一次 → 重复释放。跟你 C++ 线那个"两个控制块"是同一类错。
    Db(const Db&) = delete;
    Db& operator=(const Db&) = delete;

    bool good() const { return db_ != nullptr; }
    const std::string& lastError() const { return err_; }

    // ┌──── 你要读的就是这 20 行 ───────────────────────────┐
    // 查一个用户 → 返回 JSON 字符串；查不到返回 ""（这不算错误）
    std::string findUser(int id) {
        sqlite3_stmt* st = nullptr;
        const char* sql = "SELECT id, name, email FROM user WHERE id = ?";

        if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
            err_ = std::string("prepare: ") + sqlite3_errmsg(db_);
            return "";                       // SQL 写错在这就报（第②层）
        }
        sqlite3_bind_int(st, 1, id);         // 参数从 1 开始数

        std::string out;
        if (sqlite3_step(st) == SQLITE_ROW) {   // DONE = 查不到，也是正常返回
            const char* name = (const char*)sqlite3_column_text(st, 1);
            const char* mail = (const char*)sqlite3_column_text(st, 2);
            out  = "{\"id\":" + std::to_string(sqlite3_column_int(st, 0));
            out += ",\"name\":\""  + std::string(name ? name : "") + "\"";
            out += ",\"email\":\"" + std::string(mail ? mail : "") + "\"}";
        }
        // ★ 关键顺序：列的指针在上面已经拷进 std::string 了，
        //   到这里 finalize 才安全。反过来写就是"读到已释放的缓冲"。
        sqlite3_finalize(st);
        return out;
    }
    // └──────────────────────────────────────────────────┘

private:
    sqlite3* db_ = nullptr;
    std::string err_;
};

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("用法: ./v9b_db_class <db路径> <id>\n"); return 1; }

    Db db(argv[1]);
    if (!db.good()) { std::printf("打开失败: %s\n", db.lastError().c_str()); return 1; }

    std::string json = db.findUser(std::atoi(argv[2]));
    if (json.empty()) {                                    // ← 将来这里变成 404
        std::printf("(查不到 id=%s)\n", argv[2]);
        return 2;
    }
    std::printf("%s\n", json.c_str());
    return 0;
}