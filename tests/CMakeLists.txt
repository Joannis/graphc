include(GoogleTest)
add_executable(graphc_tests Unit/ToolchainTest.cpp Unit/GraphTest.cpp Unit/StoreTest.cpp
  Invalidation/QueryTest.cpp)
target_link_libraries(graphc_tests PRIVATE graphc_query graphc_mlir SQLite::SQLite3 GTest::gtest_main)
gtest_discover_tests(graphc_tests DISCOVERY_MODE PRE_TEST)
add_test(NAME cli.version COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/version.py $<TARGET_FILE:graphc>)
