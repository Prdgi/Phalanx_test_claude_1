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
