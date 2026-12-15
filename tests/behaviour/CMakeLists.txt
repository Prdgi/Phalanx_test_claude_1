# Behaviour tests are black-box scenarios through the public API only.
# One executable per area, named after the glossary.
add_executable(phalanx_behaviour_commands command_submission_test.cpp)
target_link_libraries(phalanx_behaviour_commands PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_commands)

add_executable(phalanx_behaviour_stages stage_routing_test.cpp)
target_link_libraries(phalanx_behaviour_stages PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_stages)

add_executable(phalanx_behaviour_failures failure_mark_test.cpp)
target_link_libraries(phalanx_behaviour_failures PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_failures)

add_executable(phalanx_behaviour_queue worker_queue_test.cpp)
target_link_libraries(phalanx_behaviour_queue PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_queue)

add_executable(phalanx_behaviour_priority priority_test.cpp)
target_link_libraries(phalanx_behaviour_priority PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_priority)

add_executable(phalanx_behaviour_serial_keys serial_key_test.cpp)
target_link_libraries(phalanx_behaviour_serial_keys PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_serial_keys)

add_executable(phalanx_behaviour_diagnostics diagnostics_test.cpp)
target_link_libraries(phalanx_behaviour_diagnostics PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_diagnostics)

add_executable(phalanx_behaviour_shutdown shutdown_test.cpp)
target_link_libraries(phalanx_behaviour_shutdown PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_shutdown)

add_executable(phalanx_behaviour_context context_test.cpp)
target_link_libraries(phalanx_behaviour_context PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_context)

add_executable(phalanx_behaviour_follow_ons follow_on_test.cpp)
target_link_libraries(phalanx_behaviour_follow_ons PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_follow_ons)

add_executable(phalanx_behaviour_modules module_lifecycle_test.cpp)
target_link_libraries(phalanx_behaviour_modules PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_modules)

add_executable(phalanx_behaviour_observers observer_declaration_test.cpp)
target_link_libraries(phalanx_behaviour_observers PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_observers)

# The C boundary: the module in c_module.c is plain C, so no C++ type can cross.
add_executable(phalanx_behaviour_c_boundary c_boundary_test.cpp c_module.c)
set_source_files_properties(c_module.c PROPERTIES LANGUAGE C)
set_target_properties(phalanx_behaviour_c_boundary PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON
  C_EXTENSIONS OFF)
target_link_libraries(phalanx_behaviour_c_boundary PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_c_boundary)

# Loading a module from a shared library. The sample module is plain C, links nothing from
# Phalanx, and is built in variants that the loader must refuse.
function(phalanx_sample_module target)
  add_library(${target} MODULE sample_module.c)
  set_source_files_properties(sample_module.c PROPERTIES LANGUAGE C)
  set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF C_VISIBILITY_PRESET hidden PREFIX "")
  target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_compile_definitions(${target} PRIVATE ${ARGN})
  target_link_libraries(${target} PRIVATE phalanx_warnings)
endfunction()
phalanx_sample_module(sample_module)
phalanx_sample_module(sample_module_future SAMPLE_BOUNDARY_VERSION=999u)
phalanx_sample_module(sample_module_no_manifest SAMPLE_NO_MANIFEST)
phalanx_sample_module(sample_module_broken SAMPLE_BROKEN_OBSERVER)

add_executable(phalanx_behaviour_module_loading module_loading_test.cpp)
target_link_libraries(phalanx_behaviour_module_loading PRIVATE
  phalanx::phalanx phalanx::module_manager phalanx_warnings Catch2::Catch2WithMain)
target_compile_definitions(phalanx_behaviour_module_loading PRIVATE
  SAMPLE_MODULE="$<TARGET_FILE:sample_module>"
  SAMPLE_MODULE_FUTURE="$<TARGET_FILE:sample_module_future>"
  SAMPLE_MODULE_NO_MANIFEST="$<TARGET_FILE:sample_module_no_manifest>"
  SAMPLE_MODULE_BROKEN="$<TARGET_FILE:sample_module_broken>")
add_dependencies(phalanx_behaviour_module_loading sample_module sample_module_future
  sample_module_no_manifest sample_module_broken)
catch_discover_tests(phalanx_behaviour_module_loading)

# Nesting in-process child instances through the instance-manager core module.
add_executable(phalanx_behaviour_instances instance_manager_test.cpp)
target_link_libraries(phalanx_behaviour_instances PRIVATE
  phalanx::phalanx phalanx::instance_manager phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_instances)

# Starting a first instance from a startup description, embedded and standalone, and the CLI
# example module.
add_executable(phalanx_behaviour_host host_test.cpp)
target_link_libraries(phalanx_behaviour_host PRIVATE
  phalanx::phalanx phalanx::host phalanx::instance_manager phalanx::cli_module phalanx_warnings
  Catch2::Catch2WithMain)
target_compile_definitions(phalanx_behaviour_host PRIVATE
  SAMPLE_MODULE="$<TARGET_FILE:sample_module>")
add_dependencies(phalanx_behaviour_host sample_module)
catch_discover_tests(phalanx_behaviour_host)

# The standalone executable reads its startup description from a file and takes commands on
# standard input.
add_test(NAME host_executable_runs_commands_from_the_command_line
  COMMAND ${CMAKE_COMMAND} -DHOST=$<TARGET_FILE:phalanx_host_executable>
    -DSAMPLE_MODULE=$<TARGET_FILE:sample_module> -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/host_executable.cmake)
