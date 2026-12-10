execute_process(
  COMMAND "${MODEL}" "${FIXTURE}" v1
  RESULT_VARIABLE rc
  OUTPUT_VARIABLE graph
  ERROR_VARIABLE diagnostic
  OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT rc STREQUAL "0")
  message(FATAL_ERROR "BPMN approval fixture import failed (${rc}): ${diagnostic}")
endif()

set(expected [=[{"id":"approval","version":"v1","initial":"start","steps":{"end":{},"review":{"approve":"end"},"start":{"submit":"review"}}}]=])
if(NOT graph STREQUAL expected)
  message(FATAL_ERROR "Unexpected BPMN approval graph\nExpected: ${expected}\nActual:   ${graph}")
endif()
