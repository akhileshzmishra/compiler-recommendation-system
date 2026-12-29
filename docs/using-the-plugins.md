# Using the plugins with Clang and LLVM

There are two plugins. Each is one shared library that Clang loads while it compiles your code.

| Plugin | File | What it does |
|---|---|---|
| `two-phase-opt` | `TwoPhase.so` | Turns objects built at start-up into constant data, and applies recommendations from a model |
| `const-map-fold` | `ConstMapFold.so` | Turns lookups in a constant `std::map` into constants, tables or hash lookups |

They need **Clang 20** on Linux, and are tested on x86-64 with libstdc++. A plugin only loads into the Clang version it was built for.
`memory-order-checker` is a separate program, not a plugin; see [its README](../memory-order-checker/README.md).

## 1. Build the plugins

On Ubuntu 24.04:

```sh
make deps                             # installs Clang 20, LLVM 20 and the other packages, uses sudo
make two-phase-opt const-map-fold
export PLUGINS=$PWD/build
```

On macOS, with Docker running:

```sh
make docker-shell                     # opens a Linux shell in this folder
make two-phase-opt const-map-fold     # inside that shell
export PLUGINS=/build
```

The plugins and the programs they produce are for Linux, so on macOS run everything below inside that shell.

## 2. Compile and run a program

The simplest way is to use the wrappers in place of `clang++`. They load the plugin and pass on all other options.

```sh
AIREC_TRY_ALL=1 AIREC_REPORT=1 $PLUGINS/two-phase-opt/airec-clang++ -std=c++23 -O2 examples/demo.cpp -o /tmp/demo
/tmp/demo
```

This prints what was changed, and then the program's own output:

```
apply: applied _ZL6primes: freeze, 44 bytes in 2 blocks became constant data
apply: applied _ZL6prices: freeze, 168 bytes in 4 blocks became constant data
5 200
```

The other plugin works the same way:

```sh
MAPFOLD_REPORT=1 $PLUGINS/const-map-fold/clang++-mapfold -std=c++23 -O2 examples/demo.cpp -o /tmp/demo
```

| Variable | Effect |
|---|---|
| `AIREC_REPORT=1` | Says what was applied, and why anything else was rejected |
| `AIREC_TRY_ALL=1` | Tries `freeze` on every candidate; needs no model |
| `AIREC_RECS=FILE`, `AIREC_REWRITE_DIR=DIR` | Stored recommendations and rewrites to apply; `airec build` sets both |
| `MAPFOLD_REPORT=1` | Says which maps were folded, and what stopped the others |
| `MAPFOLD_TRUST=1` | Skips the proof that nobody changes an element. A program that does change one may crash or read old values |

Without `AIREC_TRY_ALL` or `AIREC_RECS`, `two-phase-opt` changes nothing. It also changes nothing at `-O0`.
The [`two-phase-opt` README](../two-phase-opt/README.md#use) shows how to get recommendations from a model.

## 3. Load a plugin yourself

The wrappers only add options to `clang++-20`. You can give them directly:

```sh
SO=$PLUGINS/two-phase-opt/TwoPhase.so
AIREC_TRY_ALL=1 AIREC_REPORT=1 clang++-20 -fplugin=$SO -fpass-plugin=$SO -fno-discard-value-names \
  -std=c++23 -O2 examples/demo.cpp -o /tmp/demo
```

```sh
SO=$PLUGINS/const-map-fold/ConstMapFold.so
clang++-20 -fplugin=$SO -fpass-plugin=$SO -fplugin-arg-constmapfold-report \
  -std=c++23 -O2 examples/demo.cpp -o /tmp/demo
```

Both `-fplugin` and `-fpass-plugin` are needed: the first runs the part that reads your source code, the second the part that changes LLVM IR.
`-fno-discard-value-names` keeps parameter names, which `specialize` uses to find the right parameter.

`const-map-fold` takes options where its wrapper takes variables: `-fplugin-arg-constmapfold-report` and `-fplugin-arg-constmapfold-trust-const`.

To use both plugins, give the options for both. In the example, `const-map-fold` then handles the map and `two-phase-opt` the vector:

```sh
A=$PLUGINS/two-phase-opt/TwoPhase.so B=$PLUGINS/const-map-fold/ConstMapFold.so
AIREC_TRY_ALL=1 AIREC_REPORT=1 clang++-20 -fplugin=$A -fpass-plugin=$A -fplugin=$B -fpass-plugin=$B \
  -fno-discard-value-names -fplugin-arg-constmapfold-report -std=c++23 -O2 examples/demo.cpp -o /tmp/demo
```

## 4. Use a plugin in a CMake project

Set the wrapper as the compiler, in a new build folder. The variables apply when you build:

```sh
cmake -S YOUR_PROJECT -B /tmp/your-build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=$PLUGINS/two-phase-opt/airec-clang++
AIREC_TRY_ALL=1 AIREC_REPORT=1 cmake --build /tmp/your-build
```

Always set a build type: without one, CMake does not optimise, and `two-phase-opt` does nothing.
For other build systems, set `CXX` to the wrapper, for example `make CXX=$PLUGINS/two-phase-opt/airec-clang++`.

## 5. Look at the LLVM IR

Add `-S -emit-llvm` to see the result as LLVM IR, and compile once without the plugin to compare:

```sh
clang++-20 -std=c++23 -O2 -S -emit-llvm examples/demo.cpp -o /tmp/before.ll
AIREC_TRY_ALL=1 $PLUGINS/two-phase-opt/airec-clang++ -std=c++23 -O2 -S -emit-llvm examples/demo.cpp -o /tmp/after.ll
diff /tmp/before.ll /tmp/after.ll
```

In `after.ll`, `thirdPrime()` is just `ret i32 5`. In `before.ll` it loads the value from memory.

### `opt` cannot load the plugins

`opt -load-pass-plugin=TwoPhase.so` stops with `undefined symbol: _ZN5clang...`. The libraries also contain Clang code, and `opt` does not include Clang.
To run `two-phase-opt` on an existing IR file, give the file to `clang++` with `-fpass-plugin` only:

```sh
clang++-20 -std=c++23 -O2 -Xclang -disable-llvm-passes -S -emit-llvm examples/demo.cpp -o /tmp/raw.ll
AIREC_TRY_ALL=1 AIREC_REPORT=1 clang++-20 -fpass-plugin=$PLUGINS/two-phase-opt/TwoPhase.so -O2 /tmp/raw.ll -o /tmp/demo
```

`-disable-llvm-passes` writes the IR before LLVM optimises it, which is what the plugin expects.

## Common problems

| Problem | Cause |
|---|---|
| No report, and nothing changes | `AIREC_TRY_ALL` or `AIREC_RECS` is not set, or the code was compiled with `-O0` |
| `undefined symbol` when the plugin loads | It was loaded by `opt`, or by a Clang other than version 20 |
| `it may change: ...` or `left alone: ...` | The plugin could not prove that the change is safe. The code is compiled as usual |
| A variable is not mentioned in the report, or `other files can see it` | Make it `static`, so that no other file can change it |
| `exec format error` on macOS | The program is for Linux. Run it inside `make docker-shell` |
