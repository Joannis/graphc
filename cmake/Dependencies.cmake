set(GRAPHC_LLVM_VERSION 22.1.8)
list(APPEND CMAKE_PREFIX_PATH /opt/homebrew/opt/llvm@22 /usr/lib/llvm-22)
find_package(LLVM ${GRAPHC_LLVM_VERSION} EXACT REQUIRED CONFIG)
find_package(MLIR ${GRAPHC_LLVM_VERSION} EXACT REQUIRED CONFIG)
find_package(SQLite3 3.37 REQUIRED)
message(STATUS "GraphC toolchain: LLVM ${LLVM_PACKAGE_VERSION} at ${LLVM_DIR}, MLIR at ${MLIR_DIR}")

# Use a single shared LLVM to avoid registering globals in multiple runtimes.
add_library(graphc_llvm INTERFACE)
target_include_directories(graphc_llvm SYSTEM INTERFACE ${LLVM_INCLUDE_DIRS})
target_link_libraries(graphc_llvm INTERFACE LLVM)
add_library(graphc_mlir INTERFACE)
target_include_directories(graphc_mlir SYSTEM INTERFACE ${MLIR_INCLUDE_DIRS})
target_link_libraries(graphc_mlir INTERFACE MLIR graphc_llvm)

if(BUILD_TESTING)
  find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
  find_package(GTest 1.14 CONFIG QUIET)
  if(NOT GTest_FOUND)
    include(FetchContent)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(googletest
      URL https://codeload.github.com/google/googletest/tar.gz/refs/tags/v1.17.0
      URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c)
    FetchContent_MakeAvailable(googletest)
  endif()
endif()
