execute_process(
  COMMAND "${DUMP}" "${FIXTURES}"
  OUTPUT_VARIABLE ACTUAL
  RESULT_VARIABLE RC)
if(NOT RC EQUAL 0)
  message(FATAL_ERROR "ideas_dump exited with ${RC}")
endif()
file(READ "${EXPECTED}" WANT)
string(STRIP "${ACTUAL}" ACTUAL)
string(STRIP "${WANT}" WANT)
if(NOT ACTUAL STREQUAL WANT)
  message(FATAL_ERROR "ideas_dump output differs from ${EXPECTED}:\n${ACTUAL}")
endif()
