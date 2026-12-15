cmake_minimum_required(VERSION 3.25)
project(GraphC VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(GRAPHC_SANITIZE "Instrument GraphC with ASan and UBSan" OFF)
include(CTest)
include(cmake/Dependencies.cmake)

add_library(graphc_options INTERFACE)
target_include_directories(graphc_options INTERFACE include)
target_compile_options(graphc_options INTERFACE -Wall -Wextra -Wpedantic -Werror=return-type)
if(GRAPHC_SANITIZE)
  target_compile_options(graphc_options INTERFACE -fno-omit-frame-pointer -fsanitize=address,undefined)
  target_link_options(graphc_options INTERFACE -fsanitize=address,undefined)
endif()

add_library(graphc_graph
  lib/Graph/Database.cpp
  lib/Graph/Graph.cpp
  lib/Graph/Store.cpp
  lib/Graph/Identity.cpp
  lib/Graph/Value.cpp)
target_link_libraries(graphc_graph PUBLIC graphc_options PRIVATE graphc_llvm SQLite::SQLite3)

add_library(graphc_query lib/Query/Query.cpp lib/Query/Cache.cpp)
target_link_libraries(graphc_query PUBLIC graphc_graph PRIVATE SQLite::SQLite3)

add_executable(graphc tools/graphc/main.cpp)
target_link_libraries(graphc PRIVATE graphc_options graphc_llvm SQLite::SQLite3)
target_compile_definitions(graphc PRIVATE GRAPHC_VERSION="${PROJECT_VERSION}")

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
