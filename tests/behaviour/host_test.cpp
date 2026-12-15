#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "phalanx/cli.hpp"
#include "phalanx/diagnostics.hpp"
#include "phalanx/host.hpp"
#include "phalanx/instance.hpp"
#include "phalanx/instance_manager.hpp"

// The startup path as an embedding application uses it: the application builds the startup
// description itself and hands it to a Host on its own instance. The standalone executable
// runs the same path from a file (see host_executable.cmake).

namespace {

using phalanx::Command;
using phalanx::Instance;
using phalanx::Stage;
using phalanx::cli::Cli;
using phalanx::host::Host;

std::string load_line(std::string_view library) {
    return "load " + std::string{library} + "\n";
}

} // namespace

TEST_CASE("the framework registers no core modules itself", "[host]") {
    Instance instance;

    // Both names are free: only a host registers the core modules.
    CHECK_NOTHROW(
        instance.start_module({.name = std::string{phalanx::instance_manager::module_name}}));
    CHECK_NOTHROW(instance.start_module({.name = std::string{phalanx::host::module_name}}));
    instance.wait_until_idle();
}

TEST_CASE("a host registers the core modules in its instance", "[host]") {
    Instance instance;
    Host host{instance};
    instance.wait_until_idle();

    CHECK_THROWS_AS(
        instance.start_module({.name = std::string{phalanx::instance_manager::module_name}}),
        std::invalid_argument);
    CHECK_THROWS_AS(instance.start_module({.name = std::string{phalanx::host::module_name}}),
                    std::invalid_argument);
    CHECK(host.module().name() == phalanx::host::module_name);

    // The instance-manager it registered can spawn children.
    host.instances().spawn({.name = "world"});
    CHECK(host.instances().children() == std::vector<std::string>{"world"});
}

TEST_CASE("an embedding application starts an instance from a startup description", "[host]") {
    Instance instance;
    Host host{instance};

    const std::string description =
        "# the modules this instance runs\n\n" + load_line(SAMPLE_MODULE);
    const auto report = host.start(description);

    CHECK(report.ok());
    CHECK(report.started == std::vector<std::string>{"sample"});

    // The loaded module now handles commands, here submitted through the CLI module.
    Cli cli{instance};
    CHECK(cli.submit_line("/greet world") == "sample: hello world");
}

TEST_CASE("a startup description may set the ceiling of a module it loads", "[host]") {
    Instance instance;
    Host host{instance};

    const auto report = host.start("load --ceiling loud " + std::string{SAMPLE_MODULE} + "\n" +
                                   "load --ceiling very-high " + std::string{SAMPLE_MODULE});

    // An unknown level is a problem, never a silent default.
    CHECK(report.problems == std::vector<std::string>{"line 1: unknown priority level 'loud'"});
    CHECK(report.started == std::vector<std::string>{"sample"});
}

TEST_CASE("problems in a startup description are reported and the rest still runs", "[host]") {
    Instance instance;
    Host host{instance};

    std::mutex mutex;
    std::vector<std::string> marked;
    auto watcher = instance.add_module("watcher");
    watcher.observe(Stage::Handle, std::string{phalanx::failure_diagnostic_path},
                    [&](const Command& command) {
                        const auto diagnostic = phalanx::read_failure_diagnostic(command);
                        if (diagnostic && diagnostic->command_path == phalanx::host::start_path) {
                            const std::scoped_lock lock{mutex};
                            marked.push_back(diagnostic->mark.reason);
                        }
                    });
    instance.wait_until_idle();

    const auto report = host.start("unload everything\n"
                                   "load /no/such/library\n"
                                   "load\n" +
                                   load_line(SAMPLE_MODULE));
    instance.wait_until_idle();

    CHECK(report.started == std::vector<std::string>{"sample"});
    REQUIRE(report.problems.size() == 3);
    CHECK(report.problems[0] == "line 1: unknown directive 'unload'");
    CHECK(report.problems[1].starts_with("line 2: could not open '/no/such/library'"));
    CHECK(report.problems[2] == "line 3: load needs a library");

    // Each problem is also a failure mark; their diagnostics may run on any worker, in any order.
    auto expected = report.problems;
    std::ranges::sort(expected);
    const std::scoped_lock lock{mutex};
    std::ranges::sort(marked);
    CHECK(marked == expected);
}

TEST_CASE("only the host's own start command is carried out", "[host]") {
    Instance instance;
    Host host{instance};
    Cli cli{instance};

    const std::string outcome = cli.submit_line("/host/start " + load_line(SAMPLE_MODULE));

    CHECK(outcome == "failed: host (Handle /host/start): start commands are carried out only "
                     "for the host");
    // Nothing was loaded, so the name is still free.
    CHECK_NOTHROW(instance.start_module({.name = "sample"}));
    instance.wait_until_idle();
}

TEST_CASE("a refused start command is reported", "[host]") {
    Instance instance;
    Host host{instance};
    instance.stop();

    const auto report = host.start(load_line(SAMPLE_MODULE));

    CHECK(report.started.empty());
    CHECK(report.problems == std::vector<std::string>{"the start command was refused"});
}

TEST_CASE("the CLI module shows each command's results and failures", "[host][cli]") {
    Instance instance;
    auto dice = instance.add_module("dice");
    auto log = instance.add_module("log");
    dice.observe(Stage::Handle, "/dice",
                 [](const Command& command) { command.context.write(phalanx::result_entry, "6"); });
    log.observe(Stage::Handle, "/dice", [](const Command& command) {
        command.context.write(phalanx::result_entry, "logged");
        throw std::runtime_error("disk full");
    });
    Cli cli{instance};

    CHECK(cli.submit_line("/dice/roll") == "dice: 6\nlog: logged\n"
                                           "failed: log (Handle /dice): disk full");
    CHECK(cli.submit_line("/nobody/listens") == "no result");
    CHECK(cli.submit_line("/phalanx/failure") == "refused: the path is reserved");
    CHECK(cli.submit_line("   ").empty());
}

TEST_CASE("the CLI module reads lines until the input ends or says quit", "[host][cli]") {
    Instance instance;
    auto echo = instance.add_module("echo");
    echo.observe(Stage::Handle, "/echo", [](const Command& command) {
        command.context.write(phalanx::result_entry, command.payload);
    });
    Cli cli{instance};

    std::istringstream in{"/echo one\n\n/echo two words\nquit\n/echo never\n"};
    std::ostringstream out;
    cli.run(in, out);

    CHECK(out.str() == "> /echo one\necho: one\n> /echo two words\necho: two words\n");
}
