# compiler-recommendation-system

Three tools that find or fix what a C++ compiler leaves on the table. They are built on Clang/LLVM 20 and written in C++.

| Folder | What it does |
|---|---|
| [`two-phase-opt`](two-phase-opt/README.md) | A Clang plugin. A model recommends optimisations after semantic analysis, and each one is applied in LLVM IR only if a safety check passes |
| [`const-map-fold`](const-map-fold/README.md) | A Clang plugin. Lookups in a constant global `std::map` become constants, tables or hash lookups |
| [`memory-order-checker`](memory-order-checker/README.md) | `mocheck` finds atomic operations whose memory order is too weak, and names the order they need |

## Build

On Ubuntu 24.04:

    make deps    # installs the packages, uses sudo
    make         # builds everything in build/
    make test    # runs all tests

The first build downloads GenMC from GitHub and compiles it, which takes a few minutes.
`make help` lists the other targets, such as `make two-phase-opt` for a single tool and `make bench`.
`make LLVM=/path/to/llvm-20` uses another LLVM 20 installation.

On macOS, or any system with Docker:

    make docker              # builds everything and runs all tests in a container
    make docker RUN=bench    # runs another target
    make docker-shell        # opens a shell with all packages installed

The image holds the packages only. The source is mounted from this folder and the build is kept in a Docker volume.
It is an x86-64 image, so it runs under emulation, and slower, on Apple silicon.

GitHub Actions uses the same image to run the tests on every pull request.

The Makefile runs CMake, so the folder also opens directly in CLion.

## Use

    AIREC_TRY_ALL=1 AIREC_REPORT=1 build/two-phase-opt/airec-clang++ -std=c++23 -O2 file.cpp
    MAPFOLD_REPORT=1 build/const-map-fold/clang++-mapfold -std=c++23 -O2 file.cpp
    build/memory-order-checker/mocheck memory-order-checker/examples/mp_broken_store.cpp

The guide [Using the plugins with Clang and LLVM](docs/using-the-plugins.md) covers loading them yourself, CMake projects and looking at the IR.

None of these needs a model or an API key. The README in each folder covers the rest, including how to connect a model.
Those READMEs also show how to build one tool on its own; there the programs are in that folder's own `build/`.
