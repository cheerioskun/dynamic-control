.PHONY: all runtime plugin test test-plugin test-acc closed-loop memcached-tools bench clean

# Auto-detect stock LLVM on PATH (e.g. apt / Homebrew) or fall back to local build/llvm.
LLVM_CONFIG ?= $(shell command -v llvm-config 2>/dev/null || echo $(CURDIR)/build/llvm/bin/llvm-config)
LLVM_DIR ?= $(shell "$(LLVM_CONFIG)" --cmakedir 2>/dev/null || echo $(CURDIR)/build/llvm/lib/cmake/llvm)
LLVM_BIN := $(shell "$(LLVM_CONFIG)" --bindir 2>/dev/null || echo $(CURDIR)/build/llvm/bin)
CLANG ?= $(LLVM_BIN)/clang++
PLUGIN := $(CURDIR)/build/plugin/DynamicControlPlugin.so

all: runtime plugin

runtime:
	cmake -S . -B build/runtime -DCMAKE_BUILD_TYPE=Release
	cmake --build build/runtime --parallel

plugin:
	cmake -S plugin -B build/plugin -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR="$(LLVM_DIR)"
	cmake --build build/plugin --parallel

test: runtime
	ctest --test-dir build/runtime --output-on-failure

test-plugin: plugin
	python3 tests/compiler.py --clang "$(CLANG)" --plugin "$(PLUGIN)"

test-acc:
	cmake -S acc -B build/acc -DCMAKE_BUILD_TYPE=Release
	cmake --build build/acc --parallel
	ctest --test-dir build/acc --output-on-failure

closed-loop: plugin
	cmake -S examples/closed_loop -B build/closed_loop -DCMAKE_BUILD_TYPE=Release \
		-DDC_CLANG="$(CLANG)" -DDC_PLUGIN="$(PLUGIN)"
	cmake --build build/closed_loop --parallel

memcached-tools: plugin
	cmake -S examples/memcached -B build/memcached -DCMAKE_BUILD_TYPE=Release
	cmake --build build/memcached --parallel

bench: plugin
	cmake -S . -B build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release \
		-DDC_BUILD_BENCH=ON -DBUILD_TESTING=OFF \
		-DDC_CLANG="$(CLANG)" -DDC_PLUGIN="$(PLUGIN)"
	cmake --build build/bench --parallel
	python3 bench/run.py

clean:
	rm -rf build/runtime build/plugin build/acc build/closed_loop build/memcached build/bench build/tests
