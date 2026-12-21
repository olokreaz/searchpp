add_executable(semgraph_tests test.cpp)
target_link_libraries(semgraph_tests PRIVATE indexer query)
add_test(NAME semgraph_integration COMMAND semgraph_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixture ${CMAKE_CURRENT_BINARY_DIR}/fixture)
