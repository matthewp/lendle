cmake_minimum_required(VERSION 3.20)
# Build with the clang++ shipped in the LLVM release: its libclang-cpp is
# built against libc++, so we must be too.
project(lendle C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Clang REQUIRED CONFIG)
message(STATUS "Using LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_INSTALL_PREFIX}")

set(LENDLE_RESOURCE_DIR "${LLVM_LIBRARY_DIR}/clang/${LLVM_VERSION_MAJOR}")

# The checker core is C (and checks itself with lendle: make test).
add_library(lendle-core STATIC
  core/arena.c
  core/sets.c
  core/check.c
  core/analyze.c
  core/dump.c)
target_include_directories(lendle-core PRIVATE include)
set_target_properties(lendle-core PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
target_compile_options(lendle-core PRIVATE -Wall -Wextra -Wno-unknown-pragmas -Wno-unused-function)

add_executable(lendle
  tool/main.cpp
  tool/Frontend.cpp
  tool/Annotations.cpp)
target_include_directories(lendle PRIVATE include)
target_link_libraries(lendle PRIVATE lendle-core)
target_include_directories(lendle SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
target_compile_definitions(lendle PRIVATE ${LLVM_DEFINITIONS}
  LENDLE_RESOURCE_DIR="${LENDLE_RESOURCE_DIR}")
target_compile_options(lendle PRIVATE -stdlib=libc++ -fno-rtti -Wall -Wno-unused-parameter)
set(LIBCXX_DIR "${LLVM_LIBRARY_DIR}/x86_64-unknown-linux-gnu")
target_link_directories(lendle PRIVATE ${LLVM_LIBRARY_DIR} ${LIBCXX_DIR})
target_link_options(lendle PRIVATE -stdlib=libc++)
target_link_libraries(lendle PRIVATE clang-cpp)
set_target_properties(lendle PROPERTIES
  BUILD_RPATH "${LLVM_LIBRARY_DIR};${LIBCXX_DIR}"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
