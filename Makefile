# bc-check: build with CMake against the LLVM release in ~/.local/opt.
LLVM ?= $(HOME)/.local/opt/llvm-20.1.8
BUILD ?= build

all: $(BUILD)/bc-check

$(BUILD)/Makefile: CMakeLists.txt
	cmake -S . -B $(BUILD) -DCMAKE_CXX_COMPILER=$(LLVM)/bin/clang++ -DCMAKE_C_COMPILER=$(LLVM)/bin/clang \
	  -DClang_DIR=$(LLVM)/lib/cmake/clang -DLLVM_DIR=$(LLVM)/lib/cmake/llvm

$(BUILD)/bc-check: $(BUILD)/Makefile $(wildcard tool/*.cpp tool/*.h core/*.c core/*.h include/*.h)
	cmake --build $(BUILD) -j2

test: all
	python3 tests/run_tests.py

bench: all
	python3 bench/run.py --timeout $${BENCH_TIMEOUT:-60}

clean:
	rm -rf $(BUILD)

.PHONY: all test bench clean
