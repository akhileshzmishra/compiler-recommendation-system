/* Wraps GenMC's <stdatomic.h>; see the note on weak CAS in shim/atomic. */
#ifndef MOCHECK_STDATOMIC_H
#define MOCHECK_STDATOMIC_H
#include_next <stdatomic.h>
#ifndef MOCHECK_WEAK_CAS
#undef atomic_compare_exchange_weak
#undef atomic_compare_exchange_weak_explicit
#define atomic_compare_exchange_weak atomic_compare_exchange_strong
#define atomic_compare_exchange_weak_explicit atomic_compare_exchange_strong_explicit
#endif
#endif
