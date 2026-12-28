# mocheck: find memory orders that are too weak

`mocheck` takes a small C or C++ program that uses atomics and answers three questions:

1. Can a bad outcome happen (a failed `assert`, a data race, a read of uninitialised memory)?
2. Which operation is too weak, and what does it need?
3. What does one failing execution look like?

It uses Clang to find the memory orders in your source and
[GenMC](https://github.com/MPI-SWS/genmc) 0.20.0 to explore every execution the memory model
allows. No code runs on real hardware, so the answer does not depend on your CPU or on luck.

## Use

```sh
cmake -S . -B build -G Ninja && ninja -C build   # also fetches and builds GenMC, a few minutes
./build/mocheck examples/mp_broken_store.cpp
ctest --test-dir build                           # checks every example
```

The checker is C++23. It needs GCC 14 or newer, LLVM and Clang 20, and the packages listed at the
top of `CMakeLists.txt`.

```
examples/mp_broken_store.cpp: TOO_WEAK
What goes wrong: non-atomic race
  thread 1:     line 13   writes data = 42  [plain]
                line 14   writes ready = 1  [relaxed]
  thread 2:     line 17   reads ready = 1  [acquire]  from thread 1, line 14
                line 18   reads data = 42  [plain]  from thread 1, line 13
Too weak:
  - line 14: store() uses relaxed, needs release
```

(Shortened.) Write the program as a small test: a `main` that starts two or three threads, and an
`assert` for whatever must hold.

| Verdict | Meaning | Exit code |
|---|---|---|
| `SAFE` | Every execution passes, under RC11 and under the weaker IMM model | 0 |
| `TOO_WEAK` | It can fail, and stronger orders fix it. The operations are named | 1 |
| `OTHER_BUG` | It can fail even with every order at its strongest | 2 |
| `CAUSE_UNKNOWN` | It can fail, but the search for the cause got no answer | 3 |
| `MODEL_DEPENDENT` | Passes under RC11, fails under IMM (load buffering, see limits) | 4 |
| `INCONCLUSIVE` | Could not be checked: compile error, unsupported call, timeout, stuck | 5 |

A wrong command line exits with 64. `--json` prints the same report for other programs to read.

## How it names the weak operation

Clang's own syntax tree gives the orders written in the source. The checker raises them and
checks again: first one at a time, then in pairs, then all together, lowering each one as far as
the program still passes. What is left is the answer. If several changes of the same size work, all of them are listed for one or two operations.
With three or more operations, one working set is listed, and others may exist.

## Results

- **Examples:** 26 of 26 get the expected verdict and name exactly the intended lines. They cover
  message passing, store buffering, a spinlock, a single-producer queue, double-checked locking and
  a lock-free stack. Two are bugs no memory order can fix, and one is load buffering.
- **Second tool:** herd7 with its own `rc11.cat` agrees on 90 of 90 order combinations for message
  passing (9) and store buffering (81). See `crosscheck/compare_herd7.cpp`, which takes the herd7 binary and
  its `herd/libdir` directory as arguments.
- **ThreadSanitizer (Clang 20, x86-64, 60 runs each):**

| Programs | ThreadSanitizer | mocheck |
|---|---|---|
| 13 broken ones containing a data race | Reported in 57 to 60 of 60 runs | Found, weak operation named where there is one |
| 2 broken store buffering ones | Never reported | Found, weak operations named |
| Correct message passing with fences | Wrongly reported in 60 of 60 runs | `SAFE` |

So on these examples ThreadSanitizer already finds the races. What mocheck adds is the bugs that
are not data races, fences, naming the operation, and a full search instead of a sample.

## What already exists

| Tool | Can catch | Cannot catch, or does not do |
|---|---|---|
| [GenMC](https://github.com/MPI-SWS/genmc/blob/master/doc/manual/usage.md) | Assertion failures, data races and memory errors in C, C++ and Rust, over all executions under RC11, IMM and others | Needs finite, deterministic tests. Shows the failure, not which order to change |
| [CDSChecker](https://plrg.ics.uci.edu/software_page/42-2/) | Explores the behaviours of C/C++11 atomics exhaustively in unit tests | Only the C `thrd_t` threads and parts of the libraries. Endless programs need a bound |
| [herd7](https://github.com/herd/herdtools7) | All outcomes of a litmus test under a model you choose, including several C11 ones | Not real programs. The kernel's guide lists [no loops, arrays, structures or functions](https://docs.kernel.org/dev-tools/lkmm/docs/litmus-tests.html) for its C tests |
| [ThreadSanitizer](https://clang.llvm.org/docs/ThreadSanitizer.html) | Data races in large real programs | Only what happens in that run. Fences are [marked not implemented](https://lists.llvm.org/pipermail/llvm-commits/Week-of-Mon-20250602/1647810.html) in the code a 2025 patch set out to change |
| [Relacy](https://sites.google.com/site/1024cores/home/relacy-race-detector) | Races, deadlocks, livelocks, failed asserts and more, by random or full search | `consume` is treated as `acquire`. Code has to be written against its own library |

GenMC was the sensible base: it works on Clang's LLVM output, searches exhaustively and is
maintained. The Relacy remark about its own library is from my general knowledge, not from the
linked page.

## Limits

- **It checks the test, not the code in general.** `SAFE` covers only the threads, calls and asserts
  you wrote. Without an assert, a wrong value goes unnoticed unless it is also a race.
- **Small programs only.** The number of executions grows very fast with threads and operations.
  Loops must end. `--unroll=N` cuts them off, and then `SAFE` holds only up to that cut.
- **Load buffering.** ISO C++ lets two relaxed loads each see the other thread's later store. RC11
  forbids it. IMM is run as a second check for this. IMM is a hardware-level model, so
  `MODEL_DEPENDENT` means "look closer", not "proven broken".
- **Clang's optimiser is not checked.** The memory model is applied to the unoptimised program. A
  compiler bug, or a specific CPU, is out of scope.
- **Weak compare-exchange** is checked as the strong kind, with a note in the output. With
  `--weak-cas`, GenMC 0.20.0 crashed or ran without end on a lock-free stack.
- **Only orders written as `memory_order_...` in the main file** can be named. Orders in your own
  headers, and the C++20 spelling `memory_order::release`, are not handled. For a named constant it
  suggests only `seq_cst`.
- **It suggests stronger orders only.** It does not suggest adding a fence or a mutex, and does not
  yet say when an order is stronger than needed.
- **Few library headers.** `<atomic>`, `<thread>`, `<mutex>` and `<cassert>` work through small
  replacements in `shim/`. `<memory>`, `<iostream>` and `<condition_variable>` do not compile.
- **Stuck threads are not reported.** Deadlock and endless waiting are not treated as failures.
- **`consume` is treated as `acquire`,** which is also what Clang does.

## Choices I guessed

- RC11 as the main model, because GenMC and herd7 both support it.
- A data race counts as a failure even if every assert holds, because it is undefined behaviour.
- The best fix is the one that changes the fewest operations, not the fastest one on a given CPU.
