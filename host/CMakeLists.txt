# The host: the shared startup path (a library, for embedding applications too) and the
# standalone executable, which reads the startup description from a file and runs the CLI
# example module on standard input.
add_library(phalanx_host STATIC src/host.cpp)
add_library(phalanx::host ALIAS phalanx_host)

target_include_directories(phalanx_host PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(phalanx_host
  PUBLIC phalanx::phalanx phalanx::instance_manager
  PRIVATE phalanx::module_manager phalanx_warnings)

add_executable(phalanx_host_executable src/main.cpp)
set_target_properties(phalanx_host_executable PROPERTIES OUTPUT_NAME phalanx-host)
target_link_libraries(phalanx_host_executable PRIVATE
  phalanx::host phalanx::cli_module phalanx_warnings)
