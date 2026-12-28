// Load buffering: ISO C++ allows both loads to read 1, but RC11 rules it out.
// EXPECT: MODEL_DEPENDENT
#include <atomic>
#include <cassert>
#include <thread>

std::atomic<int> x{0}, y{0};
int r1 = 0, r2 = 0;

int main()
{
    std::thread a([] {
        r1 = x.load(std::memory_order_relaxed);
        y.store(1, std::memory_order_relaxed);
    });
    std::thread b([] {
        r2 = y.load(std::memory_order_relaxed);
        x.store(1, std::memory_order_relaxed);
    });
    a.join();
    b.join();
    assert(!(r1 == 1 && r2 == 1));
}
