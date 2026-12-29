# two-phase-opt: model recommendations in Clang, checked optimisation in LLVM IR

Updated 28 December 2026: all tools and tests are now C++; only the build description is CMake. Clang/LLVM 20.1.2, libstdc++ 13, `-std=c++23`, x86-64 Linux.

1. **Recommend, after semantic analysis.** The plugin describes each function and global variable to a model.
   The model's recommendations are attached to the declarations as `annotate` attributes, which Clang carries into LLVM IR.
2. **Apply, in LLVM IR.** The plugin reads them and applies each one only if its safety check passes.
   For `rewrite`, a second model call supplies the new IR.

A recommendation is never trusted. A wrong one costs compile time, not correctness.

## No live model has been used yet

The recommendations and IR in `tests/cases/functions.airec/` were written by Claude while building this, by someone who knew the checks.
They show that the mechanism works. They do not show how good a model's advice is on unfamiliar code.
`airec` was run end to end only with a stand-in program in place of the model. The first test with a hosted model is prepared in `experiment/`.

## The four kinds of recommendation

| Kind | Meaning | Why it is safe | Needs a model? |
|---|---|---|---|
| `freeze` | An object set up at start-up never changes | The start-up code is run at compile time, then every use is followed to prove nothing can write to it | No. `AIREC_TRY_ALL=1` tries every candidate |
| `table` | A function is slow and gets a small range of inputs | Every input in the range is computed at compile time; others run the original | To pick the function and range |
| `rewrite` | A different algorithm gives the same answer | Z3 proves equality for every input, including undefined behaviour | Yes, for the idea and the IR |
| `specialize` | One argument value is very common | The fast copy sits behind a check; the original remains | To pick the value |

`freeze` knows nothing about particular containers. The same code handles `vector`, `map`, `unordered_map`, `set`, `string`,
nested vectors, a hand-written linked list, and a variable that is not `const` but is never changed.

## Results

Nanoseconds per call, best of 15, `-O2`, shared cloud machine. An empty call costs about 0.3.

| Function | Clang | Both phases | Kind |
|---|---|---|---|
| `vector` element, constant index | 0.34 | 0.30 | freeze |
| `unordered_map::at`, constant key | 1.54 | 0.30 | freeze |
| `map::find`, constant key | 1.42 | 0.51 | freeze |
| `set::count`, constant key | 1.88 | 0.51 | freeze |
| `map::find`, run-time key | 2.91 | 2.93 | freeze, no gain |
| CRC-8 of a byte | 3.03 | 0.51 | table |
| `is_prime` below 4096 | 15.48 | 0.61 | table |
| Gray code decode | 11.47 | 0.93 | rewrite |
| Parity | 15.79 | 0.57 | rewrite |
| Reverse 32 bits | 7.30 | 1.11 | rewrite |
| Round up to a power of two | 10.28 | 0.92 | rewrite |
| Floor of log2 | 0.77 | 0.77 | rewrite proven, then dropped: Clang was already as good |
| Blend images, divisor 2, 16 pixels | 25.22 | 0.97 | specialize |

Compile time: the container test took 0.47 s without the plugin and 0.45 s with it, which is no real difference.
The function test went from 0.05 s to 6.5 s, almost all of it proofs: Gray decode 4.5 s, parity 1.9 s, the others under 0.3 s each.
Proof results are not cached yet, so every build pays this again.

## Tests

    build/run_tests        # 54 programs at -O1, -O2 and -O3: 162 of 162 pass
    build/fuzz_tests 75    # 150 random programs: no output changed

- `run_tests` includes 31 start-up objects that must not be frozen and 20 bad pieces of advice, such as a rewrite that is wrong for one input in four billion.
- `fuzz_tests` damages correct rewrites at random, and freezes containers with random contents. Every accepted result printed the same output as plain Clang.

An earlier version did miscompile: it took back an unprofitable fast path after LLVM had changed the function's arguments.
The output comparison caught it. That decision is now made before anything is changed.

The C++ test runner replaced a Python one. Both gave the same verdict and the same reason for every case.

## Use

    apt install clang-20 llvm-20-dev libclang-20-dev libz3-dev cmake ninja-build
    cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=/usr/lib/llvm-20 -DCMAKE_BUILD_TYPE=Release
    ninja -C build

    AIREC_TRY_ALL=1 AIREC_REPORT=1 build/airec-clang++ -std=c++23 -O2 file.cpp    # freeze only, no model

    export AIREC_MODEL=$PWD/build/ask_claude    # or any command that reads a prompt on stdin and prints the answer
    build/airec suggest file.cpp     # asks for recommendations, writes file.airec/recs.json
    build/airec rewrite file.cpp     # asks for replacement IR, writes file.airec/<symbol>.ll
    build/airec build file.cpp -std=c++23 -O2 -o file

Commit the `.airec` directory. Builds then use stored answers and need no model or network. Source code goes only where `AIREC_MODEL` sends it.
`ask_claude` sends it to api.anthropic.com, using `ANTHROPIC_API_KEY` or the sign-in from `ant auth login` (ant CLI: https://platform.claude.com/docs/en/cli-sdks-libraries/cli/quickstart).

`build/run_bench` prints the table above. The tools need a C++23 compiler and POSIX. JSON is read with nlohmann/json 3.11.3 (MIT), included in `third_party/`.

## Source layout

| Folder in `plugin/` | Contents |
|---|---|
| `recommendation` | The recommend phase, on Clang's AST |
| `application` | The apply phase, on LLVM IR |
| `proof` | The proofs that an object never changes and that two functions are equal |
| `interpreter` | Runs LLVM IR inside the compiler; used by `application` and `proof` |
| `common` | What both phases share |

## Limits

- `freeze`: only variables private to one file, with their own start-up code. Not function-local statics, `inline` variables or `thread_local`.
  Rejected if a pointer into the object is stored, copied with its contents, or passed to code that is not visible. Limit 4 MB.
- `freeze` with a run-time key puts the data in the file but still walks the tree. The separate `const-map-fold` plugin does better there.
- `freeze` models libstdc++'s tree and hash helpers. It has not been tried with libc++.
- `table`: one integer argument, a number as the result, at most 65,536 inputs, no maths library calls.
- `rewrite`: integers up to 64 bits, no memory, no floating point. Loops must end within a few hundred turns. Undecided counts as rejected.
- `specialize`: judged before vectorising, so a gain that comes only from vectorising is missed.
- Nothing runs at `-O0`. Link-time optimisation is not tested. One recommendation per symbol.
- A program that replaces global `operator new` will not see a frozen object's allocations.
- The interpreter, pointer analysis and Z3 encoding are about 1,000 lines of new code and are themselves trusted. A bug there could still miscompile.
- Functions that return a large object, or take one by value, are not specialised.
