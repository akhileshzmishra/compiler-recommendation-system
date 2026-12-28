// Double-checked locking, broken: the pointer is published with relaxed order.
// EXPECT: TOO_WEAK
#include <atomic>
#include <cassert>
#include <mutex>
#include <thread>

struct Config {
    int value;
    Config() : value(7) {}
};

std::atomic<Config *> instance{nullptr};
std::mutex init_mutex;

Config *get()
{
    Config *p = instance.load(std::memory_order_acquire);
    if (!p) {
        std::lock_guard<std::mutex> guard(init_mutex);
        p = instance.load(std::memory_order_relaxed);
        if (!p) {
            p = new Config;
            instance.store(p, std::memory_order_relaxed); // WEAK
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
