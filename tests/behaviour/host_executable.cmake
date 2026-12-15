# Runs phalanx-host with a startup description file that loads the sample module, feeds it
# commands on standard input, and checks what it prints. Run with -DHOST=<executable>
# -DSAMPLE_MODULE=<library> -DWORK_DIR=<directory>.
set(startup "${WORK_DIR}/host_executable_startup.txt")
set(input "${WORK_DIR}/host_executable_input.txt")
file(WRITE "${startup}" "# loaded by the standalone host\nload ${SAMPLE_MODULE}\n")
file(WRITE "${input}" "/greet world\n/nobody\nquit\n")

execute_process(COMMAND "${HOST}" --workers 2 "${startup}"
  INPUT_FILE "${input}" OUTPUT_VARIABLE output ERROR_VARIABLE errors RESULT_VARIABLE status
  TIMEOUT 30)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "phalanx-host exited with ${status}\n${output}\n${errors}")
endif()
set(expected "started sample\n> /greet world\nsample: hello world\n> /nobody\nno result\n")
if(NOT output STREQUAL expected)
  message(FATAL_ERROR "phalanx-host printed:\n${output}\nexpected:\n${expected}")
endif()

# A missing file is the host's error to report; the framework never reads it.
execute_process(COMMAND "${HOST}" "${WORK_DIR}/no_such_startup.txt"
  OUTPUT_QUIET ERROR_VARIABLE errors RESULT_VARIABLE status TIMEOUT 30)
if(NOT status EQUAL 2 OR NOT errors MATCHES "cannot read")
  message(FATAL_ERROR "a missing startup file gave ${status}: ${errors}")
endif()
message(STATUS "phalanx-host ran the startup description and the CLI")
