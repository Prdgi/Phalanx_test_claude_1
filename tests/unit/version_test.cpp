#include <catch2/catch_test_macros.hpp>

#include "phalanx/version.hpp"

TEST_CASE("the framework reports a version", "[version]") {
    REQUIRE_FALSE(phalanx::version().empty());
}
