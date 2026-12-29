# Everything needed to build and test the three tools. The source is not copied
# in: mount it at /src. `make docker` does that; see README.md.
FROM ubuntu:24.04

# `make deps` installs LLVM 20, Clang 20, GCC 14, Z3, CMake and the libraries
# GenMC needs. The list is in the Makefile, so there is only one to maintain.
# gdb is for debugging from an IDE.
COPY Makefile /tmp/deps/
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates gdb make sudo \
 && make -C /tmp/deps deps \
 && rm -rf /var/lib/apt/lists/* /tmp/deps

# Fail here, not halfway through a build, if a tool is missing.
RUN clang++-20 --version && g++-14 --version && cmake --version \
 && /usr/lib/llvm-20/bin/llvm-config --version && /usr/lib/llvm-20/bin/FileCheck --version

WORKDIR /src
CMD ["bash"]
