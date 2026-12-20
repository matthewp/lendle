# lendle: build with CMake against the LLVM release in ~/.local/opt.
LLVM ?= $(HOME)/.local/opt/llvm-20.1.8
BUILD ?= build

all: $(BUILD)/lendle

$(BUILD)/Makefile: CMakeLists.txt
	cmake -S . -B $(BUILD) -DCMAKE_CXX_COMPILER=$(LLVM)/bin/clang++ -DCMAKE_C_COMPILER=$(LLVM)/bin/clang \
	  -DClang_DIR=$(LLVM)/lib/cmake/clang -DLLVM_DIR=$(LLVM)/lib/cmake/llvm

$(BUILD)/lendle: $(BUILD)/Makefile $(wildcard tool/*.cpp tool/*.h core/*.c core/*.h include/*.h)
	cmake --build $(BUILD) -j2

test: all
	python3 tests/run_tests.py

# The primitive x place-kind matrix (also run by make test), and its Rust
# twins checked with rustc
matrix: all
	python3 tools/matrix.py --rust
	python3 tests/run_tests.py matrix

bench: all
	python3 bench/run.py --timeout $${BENCH_TIMEOUT:-60}

clean:
	rm -rf $(BUILD)

.PHONY: all test matrix bench clean
