# The module-manager core module: loads modules from shared libraries. All file and library
# loading lives here, so the framework itself stays platform and filesystem agnostic.
add_library(phalanx_module_manager STATIC src/module_manager.cpp src/library.cpp)
add_library(phalanx::module_manager ALIAS phalanx_module_manager)

target_include_directories(phalanx_module_manager PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(phalanx_module_manager
  PUBLIC phalanx::phalanx
  PRIVATE phalanx_warnings ${CMAKE_DL_LIBS})
