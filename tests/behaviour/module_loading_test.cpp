#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "phalanx/instance.hpp"
#include "phalanx/module_manager.hpp"

namespace {

using phalanx::Stage;
using phalanx::module_manager::LoadRefusal;

std::span<const std::byte> bytes_of(std::string_view text) {
    return std::as_bytes(std::span{text.data(), text.size()});
}

std::string text_of(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

/// What the sample module left in each /greet command's context, seen in Conclude.
struct Seen {
    std::mutex mutex;
    std::vector<std::string> lines;

    void add(std::string line) {
        const std::scoped_lock lock{mutex};
        lines.push_back(std::move(line));
    }
};

/// A compiled-in module that submits /greet and reports what the sample module wrote.
phalanx::Module install_client(phalanx::Instance& instance, Seen& seen) {
    auto client = instance.add_module("client");
    client.observe(Stage::Conclude, "/greet", [&seen](const phalanx::Command& command) {
        const auto gate = command.context.read("sample", "gate");
        const auto result = command.context.read("sample", phalanx::result_entry);
        seen.add("gate " + (gate ? text_of(*gate) : std::string{"<none>"}) + ", result " +
                 (result ? text_of(*result) : std::string{"<none>"}) + ", marks " +
                 std::to_string(command.context.failures().size()));
    });
    return client;
}

} // namespace

TEST_CASE("a module loaded from a library handles a command", "[module-manager]") {
    phalanx::Instance instance{{.workers = 1}};
    Seen seen;
    auto client = install_client(instance, seen);

    const auto loaded = phalanx::module_manager::load(instance, SAMPLE_MODULE);
    REQUIRE(loaded.loaded());
    CHECK(loaded.reason.empty());
    CHECK(loaded.module->name() == "sample");
    CHECK(loaded.module->version() == "1.0.0");
    instance.wait_until_idle();

    REQUIRE(client.submit("/greet", bytes_of("world")).accepted());
    instance.wait_until_idle();

    // Both observers its manifest declares ran: Gate, then Handle.
    CHECK(seen.lines == std::vector<std::string>{"gate yes, result hello world, marks 0"});
}

TEST_CASE("a loaded module unloads when it stops and can be loaded again", "[module-manager]") {
    phalanx::Instance instance{{.workers = 1}};
    Seen seen;
    auto client = install_client(instance, seen);

    REQUIRE(phalanx::module_manager::load(instance, SAMPLE_MODULE).loaded());
    instance.wait_until_idle();
    instance.stop_module("sample");

    REQUIRE(client.submit("/greet", bytes_of("nobody")).accepted());
    instance.wait_until_idle();

    REQUIRE(phalanx::module_manager::load(instance, SAMPLE_MODULE).loaded());
    instance.wait_until_idle();
    REQUIRE(client.submit("/greet", bytes_of("again")).accepted());
    instance.wait_until_idle();

    CHECK(seen.lines == std::vector<std::string>{"gate <none>, result <none>, marks 0",
                                                 "gate yes, result hello again, marks 0"});
}

TEST_CASE("the loader takes the module's permissions from its caller", "[module-manager]") {
    phalanx::Instance instance{{.workers = 1}};
    const auto loaded = phalanx::module_manager::load(instance, SAMPLE_MODULE,
                                                      {.priority_ceiling = phalanx::Priority::Low});
    REQUIRE(loaded.loaded());
    instance.wait_until_idle();

    phalanx::Priority queued = phalanx::Priority::Immediate;
    auto probe = instance.add_module("probe");
    probe.observe(Stage::Handle, "/probe", [&queued](const phalanx::Command& command) {
        queued = command.metadata.priority;
    });
    instance.wait_until_idle();
    auto sample = *loaded.module;
    REQUIRE(sample.submit("/probe", {}, phalanx::Priority::High).accepted());
    instance.wait_until_idle();
    CHECK(queued == phalanx::Priority::Low);
}

TEST_CASE("a library built for an unsupported boundary version is refused", "[module-manager]") {
    phalanx::Instance instance{{.workers = 1}};
    const auto refused = phalanx::module_manager::load(instance, SAMPLE_MODULE_FUTURE);
    CHECK_FALSE(refused.loaded());
    CHECK(refused.refusal == LoadRefusal::UnsupportedBoundary);
    CHECK(refused.reason.find("boundary version 999") != std::string::npos);

    // Nothing was started under its name.
    CHECK(phalanx::module_manager::load(instance, SAMPLE_MODULE).loaded());
}

TEST_CASE("libraries that are not loadable modules are refused with a reason", "[module-manager]") {
    phalanx::Instance instance{{.workers = 1}};

    const auto missing = phalanx::module_manager::load(instance, "no/such/library.so");
    CHECK(missing.refusal == LoadRefusal::LibraryUnavailable);
    CHECK_FALSE(missing.reason.empty());

    const auto no_manifest = phalanx::module_manager::load(instance, SAMPLE_MODULE_NO_MANIFEST);
    CHECK(no_manifest.refusal == LoadRefusal::NoManifest);
    CHECK(no_manifest.reason.find("phalanx_module_manifest") != std::string::npos);

    const auto broken = phalanx::module_manager::load(instance, SAMPLE_MODULE_BROKEN);
    CHECK(broken.refusal == LoadRefusal::InvalidManifest);
    CHECK(broken.reason.find("observer 2 has no function") != std::string::npos);

    // The broken one left nothing running, so its name is free.
    REQUIRE(phalanx::module_manager::load(instance, SAMPLE_MODULE).loaded());
    const auto twice = phalanx::module_manager::load(instance, SAMPLE_MODULE);
    CHECK(twice.refusal == LoadRefusal::NameTaken);
    instance.wait_until_idle();
}
