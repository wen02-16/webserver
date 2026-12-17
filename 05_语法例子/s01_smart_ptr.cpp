// s01_smart_ptr.cpp —— 语法点 1：智能指针（unique / shared / weak）
//
// 一句话：智能指针就是"会自己 delete 的指针"，区别只在"能不能复制、能不能观察"。
//
//   unique_ptr  独生子女证：只有一个人能拿，不能复制
//   shared_ptr  会员卡：可以复印多张，最后一张退回时房间才拆
//   weak_ptr    参观券：能进来看，但不算"持卡人"，房间拆了这张券就作废
//
// 编译：g++ -std=c++17 -g -O0 -Wall s01_smart_ptr.cpp -o s01_smart_ptr

#include <cstdio>
#include <memory>

// ── 一个会被打印生死的类，方便看清"什么时候拆" ──
struct Conn {
    int fd;
    explicit Conn(int f) : fd(f) { std::printf("    [构造] Conn fd=%d\n", fd); }
    ~Conn() { std::printf("    [析构] Conn fd=%d\n", fd); }
    void hello() const { std::printf("    hello from fd=%d\n", fd); }
};

// ── 第 4 段用：对象自己能撕一张指向自己的参观券 ──
struct Node : std::enable_shared_from_this<Node> {
    int id;
    explicit Node(int i) : id(i) { std::printf("    [构造] Node id=%d\n", id); }
    ~Node() { std::printf("    [析构] Node id=%d\n", id); }
    // weak_from_this() 是这个基类白送的：返回"指向自己的 weak_ptr"
    std::weak_ptr<Node> ticket() { return weak_from_this(); }
};

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    // ══════════════════════════════════════════════════════════
    std::printf("\n[1] unique_ptr —— 独生子女证，不能复制\n");
    std::printf("--------------------------------------------------\n");
    {
        std::unique_ptr<Conn> a = std::make_unique<Conn>(6);
        a->hello();

        // std::unique_ptr<Conn> b = a;   // ← 如果取消注释，编译直接报错
        //                                 //    "use of deleted function"

        std::printf("    出作用域了……\n");
    }   // a 自动 delete，你会看到 [析构]

    // ══════════════════════════════════════════════════════════
    std::printf("\n[2] shared_ptr —— 会员卡，可以复印\n");
    std::printf("--------------------------------------------------\n");
    {
        std::shared_ptr<Conn> a = std::make_shared<Conn>(7);
        std::printf("    手上 1 张卡，计数 = %ld\n", (long)a.use_count());

        std::shared_ptr<Conn> b = a;     // 复印一张
        std::printf("    复印后，计数 = %ld\n", (long)a.use_count());

        std::printf("    b 也能用：");
        b->hello();

        std::printf("    b 先退场……\n");
    }   // 两张卡都退掉 → 房间拆掉 → [析构]

    // ══════════════════════════════════════════════════════════
    std::printf("\n[3] weak_ptr —— 参观券，不算持卡人\n");
    std::printf("--------------------------------------------------\n");
    std::weak_ptr<Conn> wp;              // 先准备一张空券
    {
        std::shared_ptr<Conn> a = std::make_shared<Conn>(8);
        std::printf("    计数 = %ld\n", (long)a.use_count());

        wp = a;                          // 撕一张参观券给他
        std::printf("    撕券后计数 = %ld  ← 没有变！这就是\"不占名额\"\n",
                    (long)a.use_count());

        // 想进门，必须先 lock() 换成一张临时会员卡
        if (std::shared_ptr<Conn> p = wp.lock()) {
            std::printf("    lock 成功，进门：");
            p->hello();
        }
        std::printf("    最后一张卡退场……\n");
    }   // 房间拆了

    std::printf("    房间已拆，再 lock 一次：\n");
    if (std::shared_ptr<Conn> p = wp.lock()) {
        std::printf("    不该打印这一行\n");
    } else {
        std::printf("    lock 返回空 —— 这就是 V6 里 worker 交活回来时那次\"丢弃\"\n");
    }

    // ══════════════════════════════════════════════════════════
    std::printf("\n[4] enable_shared_from_this —— 对象自己撕自己的券\n");
    std::printf("--------------------------------------------------\n");
    {
        std::shared_ptr<Node> n = std::make_shared<Node>(42);
        std::printf("    计数 = %ld\n", (long)n.use_count());

        std::weak_ptr<Node> t = n->ticket();   // 对象内部调 weak_from_this()
        std::printf("    拿到票，计数 = %ld  ← 还是不变\n", (long)n.use_count());

        if (std::shared_ptr<Node> p = t.lock()) {
            std::printf("    lock 成功，id = %d\n", p->id);
        }
    }
    std::printf("    房间拆了\n");

    // ══════════════════════════════════════════════════════════
    std::printf("\n[5] 换个位置就崩：weak_from_this() 在构造函数里调\n");
    std::printf("--------------------------------------------------\n");
    std::printf("    构造函数跑的时候，shared_ptr 还没建好，\n");
    std::printf("    weak_from_this() 拿不到东西（返回空的券）。\n");
    std::printf("    所以 V6 里这句必须写在 handleread() 里，不能写在 Connection 构造里。\n");

    std::printf("\n全部结束\n");
    return 0;
}