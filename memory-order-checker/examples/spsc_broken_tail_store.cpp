// SPSC queue, broken: the producer publishes the slot with relaxed order.
// EXPECT: TOO_WEAK
#include <atomic>
#include <cassert>
#include <thread>

// Ring buffer with one usable slot, so the second push must reuse memory.
template <class T, unsigned Slots> class SpscQueue {
    T buf_[Slots]{};
    std::atomic<unsigned> head_{0}, tail_{0};

public:
    bool push(T v)
    {
        unsigned t = tail_.load(std::memory_order_relaxed);
        unsigned next = (t + 1) % Slots;
        if (next == head_.load(std::memory_order_acquire))
            return false;
        buf_[t] = v;
        tail_.store(next, std::memory_order_relaxed); // WEAK
        return true;
    }
    bool pop(T &out)
    {
        unsigned h = head_.load(std::memory_order_relaxed);
        if (h == tail_.load(std::memory_order_acquire))
            return false;
        out = buf_[h];
        head_.store((h + 1) % Slots, std::memory_order_release);
        return true;
    }
};

SpscQueue<int, 2> q;

int main()
{
    std::thread producer([] {
        for (int i = 1; i <= 3; ++i)
            while (!q.push(i)) {
            }
    });
    std::thread consumer([] {
        for (int i = 1; i <= 3; ++i) {
            int v = 0;
            while (!q.pop(v)) {
            }
            assert(v == i);
        }
    });
    producer.join();
    consumer.join();
}
