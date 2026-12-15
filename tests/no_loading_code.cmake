# Fails if the framework library references a dynamic loading function: loading belongs to the
# module-manager core module, never the framework. Run with -DNM=<nm> -DLIBRARY=<path>.
execute_process(COMMAND "${NM}" "${LIBRARY}" OUTPUT_VARIABLE symbols RESULT_VARIABLE status
  ERROR_QUIET)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "could not list the symbols of ${LIBRARY}")
endif()
foreach(symbol dlopen dlsym LoadLibrary GetProcAddress)
  string(REGEX MATCH "[^A-Za-z0-9_]_*${symbol}[A-Za-z0-9_]*" found "${symbols}")
  if(found)
    message(FATAL_ERROR "the framework references ${found}; loading belongs in module-manager")
  endif()
endforeach()
message(STATUS "no loading code in ${LIBRARY}")
