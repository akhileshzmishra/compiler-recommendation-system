/* Message passing in C11, broken: the flag is stored with relaxed order. */
/* EXPECT: TOO_WEAK */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

int data;
atomic_int ready;

static void *producer(void *arg)
{
    data = 42;
    atomic_store_explicit(&ready, 1, memory_order_relaxed); /* WEAK */
    return NULL;
}

static void *consumer(void *arg)
{
    if (atomic_load_explicit(&ready, memory_order_acquire))
        assert(data == 42);
    return NULL;
}

int main(void)
{
    pthread_t a, b;
    pthread_create(&a, NULL, producer, NULL);
    pthread_create(&b, NULL, consumer, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    return 0;
}
