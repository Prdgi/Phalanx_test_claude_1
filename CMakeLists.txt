cmake_minimum_required(VERSION 3.20)
# C is enabled only to prove the C boundary header compiles as C.
project(phalanx VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PHALANX_BUILD_TESTS "Build the unit and behaviour tests" ON)
option(PHALANX_BUILD_DOCS "Add the Doxygen docs target" OFF)
option(PHALANX_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

# Shared warning flags, linked by every Phalanx target.
add_library(phalanx_warnings INTERFACE)
if(MSVC)
  target_compile_options(phalanx_warnings INTERFACE /W4 $<$<COMPILE_LANGUAGE:CXX>:/permissive->)
  if(PHALANX_WARNINGS_AS_ERRORS)
    target_compile_options(phalanx_warnings INTERFACE /WX)
  endif()
else()
  target_compile_options(phalanx_warnings INTERFACE -Wall -Wextra -Wpedantic)
  if(PHALANX_WARNINGS_AS_ERRORS)
    target_compile_options(phalanx_warnings INTERFACE -Werror)
  endif()
endif()

add_subdirectory(src)
add_subdirectory(modules/module-manager)
add_subdirectory(modules/instance-manager)
add_subdirectory(examples/cli-module)
add_subdirectory(host)

if(PHALANX_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(PHALANX_BUILD_DOCS)
  find_package(Doxygen REQUIRED)
  configure_file(Doxyfile.in ${CMAKE_BINARY_DIR}/Doxyfile @ONLY)
  add_custom_target(docs
    COMMAND ${DOXYGEN_EXECUTABLE} ${CMAKE_BINARY_DIR}/Doxyfile
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Generating API documentation with Doxygen"
    VERBATIM)
endif()
