cmake_minimum_required(VERSION 3.20)
# Build with the clang++ shipped in the LLVM release: its libclang-cpp is
# built against libc++, so we must be too.
project(bc-check CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Clang REQUIRED CONFIG)
message(STATUS "Using LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_INSTALL_PREFIX}")

set(BC_RESOURCE_DIR "${LLVM_LIBRARY_DIR}/clang/${LLVM_VERSION_MAJOR}")

add_executable(bc-check
  tool/main.cpp
  tool/Checker.cpp
  tool/Annotations.cpp)
target_include_directories(bc-check SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
target_compile_definitions(bc-check PRIVATE ${LLVM_DEFINITIONS}
  BC_RESOURCE_DIR="${BC_RESOURCE_DIR}")
target_compile_options(bc-check PRIVATE -stdlib=libc++ -fno-rtti -Wall -Wno-unused-parameter)
set(LIBCXX_DIR "${LLVM_LIBRARY_DIR}/x86_64-unknown-linux-gnu")
target_link_directories(bc-check PRIVATE ${LLVM_LIBRARY_DIR} ${LIBCXX_DIR})
target_link_options(bc-check PRIVATE -stdlib=libc++)
target_link_libraries(bc-check PRIVATE clang-cpp)
set_target_properties(bc-check PROPERTIES
  BUILD_RPATH "${LLVM_LIBRARY_DIR};${LIBCXX_DIR}"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
