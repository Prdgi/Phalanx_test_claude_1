# Behaviour tests are black-box scenarios through the public API only.
# One executable per area, named after the glossary.
add_executable(phalanx_behaviour_commands command_submission_test.cpp)
target_link_libraries(phalanx_behaviour_commands PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_behaviour_commands)
