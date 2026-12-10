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
  find_package(nlohmann_json REQUIRED)
  add_library(workflow_query_kernel STATIC ../query-kernel.cpp)
  target_compile_features(workflow_query_kernel PRIVATE cxx_std_17)
  add_executable(workflow_temporal_tests temporal_tests.cpp)
  target_link_libraries(workflow_temporal_tests PRIVATE raftdb_workflow SQLite::SQLite3)
  add_executable(workflow_raftdb_local ../native-runtime.cpp)
  target_compile_features(workflow_raftdb_local PRIVATE cxx_std_17)
  target_link_libraries(workflow_raftdb_local PRIVATE SQLite::SQLite3 nlohmann_json::nlohmann_json workflow_query_kernel)
  add_test(NAME workflow_temporal
    COMMAND ${CMAKE_COMMAND} -DLOCAL=$<TARGET_FILE:workflow_raftdb_local>
      -DTEST=$<TARGET_FILE:workflow_temporal_tests>
      -DDB=${CMAKE_CURRENT_BINARY_DIR}/workflow-test.sqlite
      -P ${CMAKE_CURRENT_SOURCE_DIR}/temporal_test.cmake)
endif()

option(WORKFLOW_REPLICATED "Build native Raft workflow integration" ON)
if(WORKFLOW_REPLICATED AND WORKFLOW_LOCAL_SQLITE)
  find_package(OpenSSL REQUIRED)
  find_package(Threads REQUIRED)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME workflow_journal_upgrade COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/journal_upgrade_tests.py $<TARGET_FILE:workflow_raftdb_local>)
  add_executable(workflow_raftdb_cluster ../native-raft-runtime.cpp ../raft-node.cpp)
  target_compile_features(workflow_raftdb_cluster PRIVATE cxx_std_17)
  target_link_libraries(workflow_raftdb_cluster PRIVATE SQLite::SQLite3 OpenSSL::SSL OpenSSL::Crypto Threads::Threads nlohmann_json::nlohmann_json workflow_query_kernel)
  add_test(NAME workflow_raft_udp COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/replicated_tests.py
    $<TARGET_FILE:workflow_raftdb_cluster> $<TARGET_FILE:workflow_raftdb_local>)
  add_test(NAME workflow_raft_mtls COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/replicated_tests.py
    $<TARGET_FILE:workflow_raftdb_cluster> $<TARGET_FILE:workflow_raftdb_local> --tls)
  set_tests_properties(workflow_raft_udp workflow_raft_mtls PROPERTIES TIMEOUT 240)
endif()

add_executable(workflow_extension_tests extension_tests.cpp)
target_link_libraries(workflow_extension_tests PRIVATE raftdb_workflow)
add_test(NAME workflow_extensions COMMAND workflow_extension_tests)
option(WORKFLOW_XML "Build native BPMN/DMN import tools" ON)
if(WORKFLOW_XML)
  set(WORKFLOW_LIBXML2_ROOT "" CACHE PATH "Prefix of a static portable libxml2 build")
  if(WORKFLOW_LIBXML2_ROOT)
    add_library(workflow_libxml2 STATIC IMPORTED GLOBAL)
    set_target_properties(workflow_libxml2 PROPERTIES
      IMPORTED_LOCATION "${WORKFLOW_LIBXML2_ROOT}/lib/libxml2.a"
      INTERFACE_INCLUDE_DIRECTORIES "${WORKFLOW_LIBXML2_ROOT}/include/libxml2")
    set(WORKFLOW_LIBXML_TARGET workflow_libxml2)
    set(WORKFLOW_ICONV_ROOT "" CACHE PATH "Prefix of a static portable GNU libiconv build")
    if(WORKFLOW_ICONV_ROOT)
      add_library(workflow_libiconv STATIC IMPORTED GLOBAL)
      set_target_properties(workflow_libiconv PROPERTIES
        IMPORTED_LOCATION "${WORKFLOW_ICONV_ROOT}/lib/libiconv.a"
        INTERFACE_INCLUDE_DIRECTORIES "${WORKFLOW_ICONV_ROOT}/include")
      set(WORKFLOW_ICONV_TARGET workflow_libiconv)
    endif()
  else()
    find_package(LibXml2 REQUIRED)
    set(WORKFLOW_LIBXML_TARGET LibXml2::LibXml2)
  endif()
  add_library(workflow_bpmn_document STATIC bpmn_document.cpp)
  target_link_libraries(workflow_bpmn_document PUBLIC raftdb_workflow ${WORKFLOW_LIBXML_TARGET})
  if(WORKFLOW_LIBXML2_ROOT)
    target_link_libraries(workflow_bpmn_document PUBLIC m)
    if(WORKFLOW_ICONV_TARGET)
      target_link_libraries(workflow_bpmn_document PUBLIC ${WORKFLOW_ICONV_TARGET})
    endif()
  endif()
  add_executable(workflow_model_tests model_tests.cpp)
  target_link_libraries(workflow_model_tests PRIVATE workflow_bpmn_document)
  add_executable(workflow_model model_cli.cpp)
  target_link_libraries(workflow_model PRIVATE workflow_bpmn_document)
  add_executable(workflow_bpmn_bpel bpmn_bpel_cli.cpp bpmn_bpel.cpp)
  target_link_libraries(workflow_bpmn_bpel PRIVATE workflow_bpmn_document)
  add_library(workflow_bpmn_execution STATIC bpmn_execution.cpp)
  target_link_libraries(workflow_bpmn_execution PUBLIC workflow_bpmn_document)
  if(TARGET workflow_raftdb_cluster)
    target_compile_definitions(workflow_raftdb_cluster PRIVATE RAFTDB_BPMN_EXECUTION)
    target_link_libraries(workflow_raftdb_cluster PRIVATE workflow_bpmn_execution)
  endif()
  add_executable(workflow_bpmn_execute bpmn_execution_cli.cpp)
  target_link_libraries(workflow_bpmn_execute PRIVATE workflow_bpmn_execution)
  if(TARGET workflow_raftdb_cluster)
    add_test(NAME workflow_bpmn_token_journal COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/../native-client-tests.py $<TARGET_FILE:workflow_raftdb_cluster>
      --bpmn-token-journal $<TARGET_FILE:workflow_bpmn_execute>)
    set_tests_properties(workflow_bpmn_token_journal PROPERTIES TIMEOUT 240)
  endif()
  add_executable(workflow_bpmn_execution_tests bpmn_execution_tests.cpp)
  target_link_libraries(workflow_bpmn_execution_tests PRIVATE workflow_bpmn_execution)
  set(WORKFLOW_NLOHMANN_INCLUDE_DIR "" CACHE PATH "Header-only nlohmann/json include root for portable tests")
  if(WORKFLOW_NLOHMANN_INCLUDE_DIR)
    target_include_directories(workflow_bpmn_execution_tests PRIVATE "${WORKFLOW_NLOHMANN_INCLUDE_DIR}")
  else()
    find_package(nlohmann_json REQUIRED)
    target_link_libraries(workflow_bpmn_execution_tests PRIVATE nlohmann_json::nlohmann_json)
  endif()
  option(WORKFLOW_WASI "Build portable workflow executor tests for WASI" OFF)
  if(WORKFLOW_WASI)
    target_link_options(workflow_bpmn_execution_tests PRIVATE -fwasm-exceptions)
    target_link_libraries(workflow_bpmn_execution_tests PRIVATE unwind)
    set_target_properties(workflow_bpmn_execution_tests PROPERTIES SUFFIX ".wasm")
  endif()
  if(EMSCRIPTEN)
    target_link_options(workflow_bpmn_execution_tests PRIVATE
      "SHELL:--preload-file ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/execution@/fixtures"
      "SHELL:-sENVIRONMENT=web" "SHELL:-sEXIT_RUNTIME=1"
      "SHELL:-sFORCE_FILESYSTEM=1" "SHELL:-sALLOW_MEMORY_GROWTH=1")
  endif()
  add_test(NAME workflow_bpmn_execution COMMAND workflow_bpmn_execution_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/execution)
  add_test(NAME workflow_models COMMAND workflow_model_tests)
  if(NOT Python3_Interpreter_FOUND)
    find_package(Python3 QUIET COMPONENTS Interpreter)
  endif()
  if(Python3_Interpreter_FOUND)
    add_test(NAME workflow_bpmn_bpel_mapping COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/bpel-check/verify.py $<TARGET_FILE:workflow_bpmn_bpel>
      ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/bpel)
    add_test(NAME workflow_bpmn_package COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/publication_tests.py $<TARGET_FILE:workflow_model>
      ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/approval.bpmn)
  endif()
  add_executable(workflow_bpmn_document_tests bpmn_document_tests.cpp)
  target_link_libraries(workflow_bpmn_document_tests PRIVATE workflow_bpmn_document)
  add_test(NAME workflow_bpmn_documents COMMAND workflow_bpmn_document_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/document)
  add_test(NAME workflow_bpmn_approval
    COMMAND ${CMAKE_COMMAND} "-DMODEL=$<TARGET_FILE:workflow_model>"
      "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/approval.bpmn"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/bpmn_approval_test.cmake")
endif()

add_executable(workflow_sha256_tests sha256_tests.cpp)
target_link_libraries(workflow_sha256_tests PRIVATE raftdb_workflow)
add_test(NAME workflow_sha256 COMMAND workflow_sha256_tests)

add_executable(workflow_benchmark benchmark.cpp)
target_link_libraries(workflow_benchmark PRIVATE raftdb_workflow)
