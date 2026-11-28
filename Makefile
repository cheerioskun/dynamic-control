.PHONY: all runtime plugin test test-plugin test-acc bench clean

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

bench: plugin
	cmake -S . -B build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release \
		-DDC_BUILD_BENCH=ON -DBUILD_TESTING=OFF \
		-DDC_CLANG="$(CLANG)" -DDC_PLUGIN="$(PLUGIN)"
	cmake --build build/bench --parallel
	python3 bench/run.py

clean:
	rm -rf build/runtime build/plugin build/acc build/bench build/tests
