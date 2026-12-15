# The instance-manager core module: spawns in-process child instances and is a parent's only
# channel to and from them.
add_library(phalanx_instance_manager STATIC src/instance_manager.cpp)
add_library(phalanx::instance_manager ALIAS phalanx_instance_manager)

target_include_directories(phalanx_instance_manager PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(phalanx_instance_manager
  PUBLIC phalanx::phalanx
  PRIVATE phalanx_warnings)
