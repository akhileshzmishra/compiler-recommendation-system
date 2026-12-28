// Store buffering, broken: release and acquire do not stop both loads reading 0.
// EXPECT: TOO_WEAK
#include <atomic>
#include <cassert>
#include <thread>

std::atomic<int> x{0}, y{0};
int r1 = 0, r2 = 0;

int main()
{
    std::thread a([] {
        x.store(1, std::memory_order_release); // WEAK
        r1 = y.load(std::memory_order_acquire); // WEAK
    });
    std::thread b([] {
        y.store(1, std::memory_order_release); // WEAK
        r2 = x.load(std::memory_order_acquire); // WEAK
    });
    a.join();
    b.join();
    assert(r1 == 1 || r2 == 1); // at least one thread must see the other
}
