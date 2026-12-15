add_executable(phalanx_unit_tests version_test.cpp)
target_link_libraries(phalanx_unit_tests PRIVATE
  phalanx::phalanx phalanx_warnings Catch2::Catch2WithMain)
catch_discover_tests(phalanx_unit_tests)
