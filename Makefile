# Builds all three tools. `make help` lists the targets.
#
# CMake does the real work in $(BUILD), so the folder also opens in CLion and
# other editors that read CMakeLists.txt.
BUILD ?= build
LLVM ?= /usr/lib/llvm-20
CMAKE ?= cmake
CMAKE_FLAGS ?=

# Uses every core, unless -j was given.
JOBS ?= $(shell nproc)
PARALLEL = $(if $(filter -j% --jobserver%,$(MAKEFLAGS)),,-j$(JOBS))
SUBMAKE = $(MAKE) --no-print-directory $(PARALLEL) -C $(BUILD)

.PHONY: all two-phase-opt const-map-fold memory-order-checker test bench deps clean help docker docker-shell docker-image
.DEFAULT_GOAL := all

all: $(BUILD)/Makefile ## Build everything (the first build also fetches and builds GenMC)
	+$(SUBMAKE)

two-phase-opt const-map-fold memory-order-checker: $(BUILD)/Makefile ## Build one tool
	+$(SUBMAKE)/$@

test: all ## Build everything, then run all tests
	ctest --test-dir $(BUILD) --output-on-failure -j$(JOBS)

bench: all ## Build and run the benchmarks
	+$(SUBMAKE) bench
	$(BUILD)/two-phase-opt/run_bench
	cd $(BUILD)/const-map-fold && ./bench_plain && ./bench_folded

deps: ## Install the packages needed on Ubuntu 24.04 (uses sudo)
	sudo apt-get install -y g++-14 clang-20 llvm-20-dev libclang-20-dev libz3-dev cmake make git \
	  libffi-dev zlib1g-dev libedit-dev libzstd-dev libhwloc-dev llvm-20-tools python3

# For macOS and other systems without these packages. The build is kept in a
# Docker volume. The tools are only tested on x86-64, so that is the default.
DOCKER_IMAGE ?= compiler-recommendation-system-dev
DOCKER_PLATFORM ?= linux/amd64
DOCKER_RUN = docker run --rm $(shell [ -t 0 ] && echo -it) --platform $(DOCKER_PLATFORM) \
  -v "$(CURDIR)":/src -v $(DOCKER_IMAGE)-build:/build -e BUILD=/build $(DOCKER_IMAGE)
RUN ?= test

docker: docker-image ## Run a target in Docker, by default test (make docker RUN=bench)
	$(DOCKER_RUN) make $(RUN)

docker-shell: docker-image ## Open a shell with all packages installed
	$(DOCKER_RUN) bash

docker-image: ## Build the Docker image
	docker build --platform $(DOCKER_PLATFORM) -t $(DOCKER_IMAGE) .

clean: ## Remove compiled files (GenMC is kept)
	@if [ -f $(BUILD)/Makefile ]; then $(MAKE) --no-print-directory -C $(BUILD) clean; fi

help: ## Show this list
	@sed -nE 's/^([a-z][a-z -]*):[^#]*## (.*)/\1\n    \2/p' $(firstword $(MAKEFILE_LIST))

$(BUILD)/Makefile:
	$(CMAKE) -S . -B $(BUILD) -G "Unix Makefiles" -DLLVM_PREFIX=$(LLVM) $(CMAKE_FLAGS)
