# const-map-fold: a Clang plugin that removes work from constant `std::map` objects

First version, 26 December 2026. Scripts converted to C++23 and benchmark re-measured on 28 December 2026. Built and measured with Clang/LLVM 20.1.2, libstdc++ 14, `-std=c++23`, x86-64 Linux.
GCC 14.2 is used only for comparison. These are the newest versions in Ubuntu 24.04, not the newest releases.

## What it does

Given `const std::map<int, int> table = {{10, 100}, {20, 200}, ...};`

- `table.at(20)` compiles to `movl $200, %eax; retq`.
- `table.find(k)` with a run-time `k` becomes a table, a switch or a collision-free hash lookup.
- The map becomes read-only data in the program file. Nothing is built at start-up, allocated or destroyed.
- If the plugin cannot prove this is safe, the map is compiled exactly as before.

## Why compilers do not do this today

`bench/blockers.cpp` holds small versions of the same lookup of key 20, compiled with Clang at -O3.

| Version | Instructions | Folded to a constant? |
|---|---|---|
| Hand-written tree, constant data | 2 | yes |
| Same kind of tree, root set by a start-up initialiser | 15 | no |
| Hand-written heap tree, built and used in one function | 64 | no |
| Local `std::map`, built and used in one function | 54 | no |

1. **Dynamic initialisation is the main blocker.** The map is filled by code that runs before `main`.
   When Clang compiles `at_const()`, the map is a zeroed variable that something else will write, so it must load the root pointer.
   The generated code shows this: `movq _ZL5table+16(%rip), %rcx`.
2. **Heap allocation is the second.** Even with no global involved, Clang does not see through nodes linked together on the heap (rows 3 and 4).
3. **Red-black tree lookup is not a blocker by itself.** Clang walks a constant tree at compile time (row 1).
   Tree insertion is opaque, though: rebalancing is a call into the libstdc++ binary (`_Rb_tree_insert_and_rebalance`).
4. **`const` promises less than it seems to.** The map object is const, but its elements live in ordinary heap memory.
   `const_cast<int &>(m.at(1)) = 5` is therefore arguably legal C++ (my reading of the standard), and it works in practice.
   A compiler has to prove that nobody does it. The plugin does this proof.

## Results

Instructions per function at -O2. The -O3 counts are the same or close.

| Function | GCC 14 | Clang 20 | Clang 20 + plugin |
|---|---|---|---|
| int `at`, constant key | 24 | 22 | **2** |
| int `find`, constant key | 28 | 19 | **2** |
| int `find`, missing constant key | 28 | 19 | **2** |
| int `at`, missing constant key (throws) | 24 | 22 | 3 |
| int `at`, run-time key | 24 | 22 | 24 |
| string `at`, constant key | 92 | 32 | **2** |
| string `at`, constant key over 15 characters | 103 | 38 | **2** |
| string `find`, missing constant key | 26 | 81 | **2** |
| string `at`, run-time key | 82 | 7 | 56 |

GCC and Clang figures can hide calls to separate lookup functions. The 7 is mostly such a call.

Nanoseconds per lookup at -O2, best of 45 runs of 1 million lookups on a shared cloud machine. Run-time keys hit 90% of the time.

| Lookup | GCC 14 | Clang 20 | Clang 20 + plugin | Clang gain |
|---|---|---|---|---|
| int, constant key | 6.7 | 7.4 | 0.3 (empty loop) | lookup gone |
| string, constant key | 35.0 | 84.4 | 0.3 (empty loop) | lookup gone |
| int, 16 consecutive keys | 21.1 | 18.6 | 0.4 | 43x |
| int, 16 scattered keys | 20.1 | 10.0 | 1.5 | 6.6x |
| int, 256 scattered keys | 45.1 | 26.5 | 1.5 | 18x |
| int, 4096 scattered keys | 78.3 | 46.3 | 1.9 | 24x |
| string, 16 keys | 45.0 | 54.4 | 14.7 | 3.7x |
| string, 256 keys | 93.4 | 113.0 | 29.0 | 3.9x |

Costs:

- **File size.** Large maps move from the heap into the file. The benchmark, mostly its 4096-entry map, grows from 76 KB to 490 KB.
  The small 5-entry test shrinks from 4.9 KB to 3.3 KB.
- **Compile time.** The benchmark file took 2.3 s before and about 2.6 s with the plugin.

## Checks that behaviour is unchanged

- `build/run_tests` compiles each program with and without the plugin, compares the output, and checks which maps were folded. All runs pass at -O0 to -O3.
- `tests/rejects/` holds programs that must be left alone. Many of them really do modify an element through `const_cast`.
- `build/fuzz SEED` builds random maps and compares every lookup with an ordinary map. No mismatch in 25 runs, two of them under the address and undefined-behaviour sanitizers.

## How to use it

    apt install clang-20 llvm-20-dev libclang-20-dev libstdc++-14-dev cmake ninja-build
    cmake -B build -G Ninja -DCMAKE_PREFIX_PATH=/usr/lib/llvm-20 -DCMAKE_C_COMPILER=clang-20 -DCMAKE_CXX_COMPILER=clang++-20 -DCMAKE_BUILD_TYPE=Release
    ninja -C build
    MAPFOLD_REPORT=1 build/clang++-mapfold -std=c++23 -O2 your_file.cpp

`MAPFOLD_REPORT=1` says which maps were folded and points at the line that stopped any other.

`MAPFOLD_TRUST=1` skips the proof and assumes nobody `const_cast`s an element. It also accepts maps visible to other files.
A program that breaks the assumption may crash, because the data is read-only, or keep reading the old value.

Everything is C++23; only the CMake build file is not. The programs in `tools/` build into `build/`:

| Program | Use |
|---|---|
| `clang++-mapfold` | `clang++` with the plugin loaded |
| `run_tests` | all tests; `OPTS="-O2"` limits the optimisation levels |
| `fuzz SEED [MAPS] [FLAGS...]` | random-map test |
| `gen_maps` | writes the benchmark data |

`ninja -C build bench` builds `bench_plain` and `bench_folded`.

## How it works

1. `Consumer` in `plugin/` runs on the parsed source. `InitReader` evaluates the initialiser, then `ImmutabilityChecker` follows every use of the map, its iterators and
   element references, including into functions, templates and lambdas. Uses are checked against a list of known-safe ones; anything else rejects the map.
2. `Rewriter` runs before LLVM's optimiser. It writes the finished tree as constant data, deletes the construction code, and points
   `at`, `find`, `count` and `contains` at a generated lookup. LLVM's normal passes do the rest. Iteration, `lower_bound` and copying still work, on the constant tree.

## Not handled

Left alone, so still correct but not faster:

- Maps visible to other files (`extern`, class static members), unless `MAPFOLD_TRUST=1`. `inline` variables and `thread_local` are always left alone.
- Element references that escape: passed to a function in another file, stored in a class, returned by reference, address taken, or used through
  `c_str()`, `std::string_view`, `std::cref` or `std::max`.
- Value types other than integers, enums, `float`, `double`, `const char *` and `std::string`. Structs and function pointers are the main gaps.
- Key types other than integers, enums and `std::string`.
- Custom comparators, `std::less<>`, custom allocators.
- Initialisers that are not a constant list, such as a range or a lambda. `"x"s` literals and strings given with a length are not recognised.
- libc++, the libstdc++ debug mode, and targets that are not 64-bit little-endian.
- `std::unordered_map`, `std::set` and other containers. Local non-static maps.

Folded, but with work left over:

- `lower_bound`, `upper_bound`, `equal_range` and iteration walk the constant tree at run time.
- Lookups through a reference, such as a function taking `const std::map &`, also walk the tree.

Assumptions and gaps to know about:

- A program that replaces global `operator new` will no longer see the map's allocations.
- Code that wrongly reads the map before it is initialised now sees the finished map.
- Tested only on Clang 20, x86-64. The plugin uses Clang's internal interfaces, so each new major version may need small changes.
- Link-time optimisation is not tested: the linker available here was too old for Clang 20 files.
