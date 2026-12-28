// Store buffering, broken: three accesses are seq_cst but one load is only acquire.
// EXPECT: TOO_WEAK
#include <atomic>
#include <cassert>
#include <thread>

std::atomic<int> x{0}, y{0};
int r1 = 0, r2 = 0;

int main()
{
    std::thread a([] {
        x.store(1, std::memory_order_seq_cst);
        r1 = y.load(std::memory_order_seq_cst);
    });
    std::thread b([] {
        y.store(1, std::memory_order_seq_cst);
        r2 = x.load(std::memory_order_acquire); // WEAK
    });
    a.join();
    b.join();
    assert(r1 == 1 || r2 == 1); // at least one thread must see the other
}
