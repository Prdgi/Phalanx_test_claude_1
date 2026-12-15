# An example module that submits commands typed on a command line and shows their results.
add_library(phalanx_cli_module STATIC src/cli.cpp)
add_library(phalanx::cli_module ALIAS phalanx_cli_module)

target_include_directories(phalanx_cli_module PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(phalanx_cli_module
  PUBLIC phalanx::phalanx
  PRIVATE phalanx_warnings)
