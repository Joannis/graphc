cmake_minimum_required(VERSION 3.25)
project(UseGraphC LANGUAGES C CXX)
find_package(GraphC 0.1 CONFIG REQUIRED)

add_executable(increment main.cpp)
target_link_libraries(increment PRIVATE GraphC::API)
target_compile_definitions(increment PRIVATE GRAPHC_RUNNER="$<TARGET_FILE:GraphC::runner>")
