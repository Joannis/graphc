include(GoogleTest)
add_executable(graphc_tests Unit/ToolchainTest.cpp Unit/GraphTest.cpp Unit/StoreTest.cpp Unit/CompilerTest.cpp
  Invalidation/QueryTest.cpp Integration/RunnerTest.cpp Verification/TestCases.cpp
  Verification/Contracts.cpp)
target_link_libraries(graphc_tests PRIVATE graphc_verification graphc_mlir SQLite::SQLite3 GTest::gtest_main)
gtest_discover_tests(graphc_tests DISCOVERY_MODE PRE_TEST)
add_test(NAME cli.version COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/version.py $<TARGET_FILE:graphc>)
find_program(GRAPHC_FILECHECK NAMES FileCheck HINTS "${LLVM_TOOLS_BINARY_DIR}" REQUIRED)
add_test(NAME dialect.guard COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Dialect/check.py $<TARGET_FILE:graph-opt> ${GRAPHC_FILECHECK})
target_compile_definitions(graphc_tests PRIVATE GRAPHC_RUNNER="$<TARGET_FILE:graph-runner>")
add_test(NAME cli.demo COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/demo.py $<TARGET_FILE:graphc>)
