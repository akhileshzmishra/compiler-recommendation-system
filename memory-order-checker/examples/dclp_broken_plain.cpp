// Double-checked locking, broken: the pointer is not atomic at all, so no memory order can fix it.
// EXPECT: OTHER_BUG
#include <atomic>
#include <cassert>
#include <mutex>
#include <thread>

struct Config {
    int value;
    Config() : value(7) {}
};

Config * instance{nullptr};
std::mutex init_mutex;

Config *get()
{
    Config *p = instance;
    if (!p) {
        std::lock_guard<std::mutex> guard(init_mutex);
        p = instance;
        if (!p) {
            p = new Config;
            instance = p;
        }
    }
    return p;
}

int main()
{
    auto use = [] { assert(get()->value == 7); };
    std::thread a(use), b(use);
    a.join();
    b.join();
}
