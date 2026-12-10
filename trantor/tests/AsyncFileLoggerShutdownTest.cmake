file(MAKE_DIRECTORY "${TEST_DIRECTORY}")
set(log_file "${TEST_DIRECTORY}/shutdown.log")
file(REMOVE "${log_file}")

if(WIN32)
  set(ENV{PATH} "${TRANTOR_LIBRARY_DIRECTORY};$ENV{PATH}")
endif()
execute_process(
  COMMAND "${TEST_PROGRAM}"
  WORKING_DIRECTORY "${TEST_DIRECTORY}"
  TIMEOUT 10
  RESULT_VARIABLE result
  OUTPUT_VARIABLE output
  ERROR_VARIABLE error)
if(NOT result STREQUAL "0")
  message(FATAL_ERROR "Logger process exited with ${result}\n${output}\n${error}")
endif()

if(NOT EXISTS "${log_file}")
  message(FATAL_ERROR "Normal exit did not create ${log_file}")
endif()
file(READ "${log_file}" file_output)
foreach(message "default before exit" "queued before exit"
                "indexed before callback cleanup")
  if(NOT file_output MATCHES "${message}")
    message(FATAL_ERROR "Missing '${message}' in ${log_file}\n${file_output}")
  endif()
endforeach()
foreach(message "default after callback cleanup" "raw after callback cleanup"
                "indexed error after callback cleanup")
  if(NOT output MATCHES "${message}")
    message(FATAL_ERROR "Missing '${message}' on stdout\n${output}")
  endif()
endforeach()
