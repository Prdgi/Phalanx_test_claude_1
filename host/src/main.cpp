// The standalone host: reads a startup description from a file, starts the first instance
// from it, then lets a person submit commands on standard input through the CLI module.
//
// Usage: phalanx-host [--workers <count>] <startup-description-file>

#include <cstddef>
#include <exception>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

#include "phalanx/cli.hpp"
#include "phalanx/host.hpp"
#include "phalanx/instance.hpp"

namespace {

int usage() {
    std::cerr << "usage: phalanx-host [--workers <count>] <startup-description-file>\n";
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    phalanx::InstanceOptions options;
    std::string file;
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument == "--workers" && i + 1 < argc) {
            try {
                options.workers = static_cast<std::size_t>(std::stoul(argv[++i]));
            } catch (const std::exception&) {
                return usage();
            }
        } else if (file.empty() && !argument.starts_with("--")) {
            file = argument;
        } else {
            return usage();
        }
    }
    if (file.empty()) {
        return usage();
    }

    // The host reads the file; the framework only ever sees its text.
    std::ifstream stream{file, std::ios::binary};
    if (!stream) {
        std::cerr << "phalanx-host: cannot read '" << file << "'\n";
        return 2;
    }
    std::ostringstream description;
    description << stream.rdbuf();

    try {
        phalanx::Instance instance{options};
        int status = 0;
        {
            phalanx::host::Host host{instance};
            const phalanx::host::StartReport report = host.start(description.str());
            for (const auto& name : report.started) {
                std::cout << "started " << name << '\n';
            }
            for (const auto& problem : report.problems) {
                std::cerr << "phalanx-host: " << problem << '\n';
            }
            if (!report.ok()) {
                status = 1;
            }

            phalanx::cli::Cli cli{instance};
            cli.run(std::cin, std::cout);
        }
        instance.stop();
        return status;
    } catch (const std::exception& error) {
        std::cerr << "phalanx-host: " << error.what() << '\n';
        return 2;
    }
}
