include(FetchContent)
FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG v3.7.1)
FetchContent_MakeAvailable(Catch2)

list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
include(CTest)
include(Catch)

add_subdirectory(unit)
add_subdirectory(behaviour)

# The framework binary must contain no file or library loading code (issue #14). Checked where
# nm is available; MSVC builds rely on the framework target linking no loader library.
if(CMAKE_NM AND NOT MSVC)
  add_test(NAME framework_has_no_loading_code
    COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DLIBRARY=$<TARGET_FILE:phalanx>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/no_loading_code.cmake)
endif()
