// Message passing, correct: release store paired with acquire load.
// EXPECT: SAFE
#include <atomic>
#include <cassert>
#include <thread>

int data = 0;
std::atomic<bool> ready{false};

int main()
{
    std::thread producer([] {
        data = 42;
        ready.store(true, std::memory_order_release);
    });
    std::thread consumer([] {
        if (ready.load(std::memory_order_acquire))
            assert(data == 42);
    });
    producer.join();
    consumer.join();
}
