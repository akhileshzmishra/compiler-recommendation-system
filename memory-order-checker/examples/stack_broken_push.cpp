// Lock-free stack, broken: nodes are published with a relaxed CAS.
// EXPECT: TOO_WEAK
#include <atomic>
#include <cassert>
#include <thread>

struct Node {
    int value;
    Node *next;
};

std::atomic<Node *> top{nullptr};

void push(int v)
{
    Node *n = new Node{v, nullptr};
    n->next = top.load(std::memory_order_relaxed);
    while (!top.compare_exchange_weak(n->next, n, std::memory_order_relaxed, // WEAK
                                      std::memory_order_relaxed)) {
    }
}

int pop()
{
    Node *n = top.load(std::memory_order_acquire);
    while (n && !top.compare_exchange_weak(n, n->next, std::memory_order_acquire,
                                           std::memory_order_acquire)) {
    }
    return n ? n->value : -1; // nodes are never freed, so there is no ABA problem
}

int main()
{
    std::thread a([] { push(1); });
    std::thread b([] { push(2); });
    std::thread c([] {
        int v = pop();
        assert(v == -1 || v == 1 || v == 2);
    });
    a.join();
    b.join();
    c.join();
}
