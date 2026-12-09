cmake_minimum_required(VERSION 3.16)
project(raftdb_workflow LANGUAGES CXX)
add_library(raftdb_workflow INTERFACE)
target_include_directories(raftdb_workflow INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(raftdb_workflow INTERFACE cxx_std_17)
add_executable(workflow_tests tests.cpp)
target_link_libraries(workflow_tests PRIVATE raftdb_workflow)
enable_testing()
add_test(NAME workflow_kernel COMMAND workflow_tests)

option(WORKFLOW_LOCAL_SQLITE "Build native local RaftDB adapter tests" ON)
if(WORKFLOW_LOCAL_SQLITE)
  find_package(SQLite3 REQUIRED)
  add_executable(workflow_temporal_tests temporal_tests.cpp)
  target_link_libraries(workflow_temporal_tests PRIVATE raftdb_workflow SQLite::SQLite3)
  add_executable(workflow_raftdb_local ../native-runtime.cpp)
  target_compile_features(workflow_raftdb_local PRIVATE cxx_std_17)
  target_link_libraries(workflow_raftdb_local PRIVATE SQLite::SQLite3)
  add_test(NAME workflow_temporal
    COMMAND ${CMAKE_COMMAND} -DLOCAL=$<TARGET_FILE:workflow_raftdb_local>
      -DTEST=$<TARGET_FILE:workflow_temporal_tests>
      -DDB=${CMAKE_CURRENT_BINARY_DIR}/workflow-test.sqlite
      -P ${CMAKE_CURRENT_SOURCE_DIR}/temporal_test.cmake)
endif()
