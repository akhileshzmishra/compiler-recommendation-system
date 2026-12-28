// Spinlock, broken: unlock uses relaxed order.
// EXPECT: TOO_WEAK
#include <atomic>
#include <cassert>
#include <thread>

class Spinlock {
    std::atomic<bool> locked_{false};

public:
    void lock()
    {
        while (locked_.exchange(true, std::memory_order_acquire)) {
        }
    }
    void unlock() { locked_.store(false, std::memory_order_relaxed); } // WEAK
};

Spinlock mutex_;
int counter = 0;

void increment()
{
    mutex_.lock();
    ++counter;
    mutex_.unlock();
}

int main()
{
    std::thread a(increment), b(increment);
    a.join();
    b.join();
    assert(counter == 2);
}
