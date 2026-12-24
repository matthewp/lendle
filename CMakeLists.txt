cmake_minimum_required(VERSION 3.20)
# Build with the clang++ shipped in the LLVM release: its libclang-cpp is
# built against libc++, so we must be too.
project(lendle C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# LENDLE_STATIC=ON (release builds) links Clang/LLVM from their static
# libraries, with zlib and zstd, and on Linux libc++ too, so the binary
# needs no LLVM installed where it runs. The default links the shared
# libclang-cpp.
option(LENDLE_STATIC "Link Clang, LLVM and libc++ statically" OFF)
if(LENDLE_STATIC AND NOT APPLE)
  set(ZLIB_USE_STATIC_LIBS ON)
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
# LENDLE_VERSION is printed by --version; release builds pass the tag.
if(NOT LENDLE_VERSION)
  set(LENDLE_VERSION "dev")
endif()
target_compile_definitions(lendle PRIVATE LENDLE_VERSION="${LENDLE_VERSION}"
  LENDLE_LLVM_VERSION="${LLVM_PACKAGE_VERSION}")

if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
  # libc++ is the system C++ library
  set(LIBCXX_DIR "")
else()
  target_compile_options(lendle PRIVATE -stdlib=libc++)
  target_link_options(lendle PRIVATE -stdlib=libc++)
  set(LIBCXX_DIR "${LLVM_LIBRARY_DIR}/${LLVM_HOST_TRIPLE}")
  if(NOT EXISTS "${LIBCXX_DIR}")
    set(LIBCXX_DIR "${LLVM_LIBRARY_DIR}/x86_64-unknown-linux-gnu")
  endif()
  # the release's libc++ (elsewhere the release's own libc++.a must not
  # shadow the system one)
  target_link_directories(lendle PRIVATE ${LLVM_LIBRARY_DIR} ${LIBCXX_DIR})
endif()
target_compile_options(lendle PRIVATE -fno-rtti -Wall -Wno-unused-parameter)

if(LENDLE_STATIC)
  target_link_libraries(lendle PRIVATE
    clangTooling clangFrontend clangDriver clangSerialization clangParse
    clangSema clangAnalysis clangASTMatchers clangAST clangEdit clangLex
    clangBasic)
  if(NOT APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    # libc++.a and libc++abi.a from the LLVM release; unwinding from libgcc
    target_link_options(lendle PRIVATE -static-libstdc++ -static-libgcc
      -Wl,-z,relro,-z,now)
    target_link_libraries(lendle PRIVATE ${LIBCXX_DIR}/libc++abi.a)
  endif()
  # nothing to find at run time but the C library, so no RUNPATH pointing
  # into the build machine's LLVM
  set_target_properties(lendle PROPERTIES SKIP_BUILD_RPATH ON)
else()
  target_link_libraries(lendle PRIVATE clang-cpp)
  if(TARGET LLVM)
    # an LLVM built as one shared library (FreeBSD's package): libclang-cpp
    # doesn't carry it
    target_link_libraries(lendle PRIVATE LLVM)
  endif()
  set_target_properties(lendle PROPERTIES BUILD_RPATH "${LLVM_LIBRARY_DIR};${LIBCXX_DIR}")
endif()
set_target_properties(lendle PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
