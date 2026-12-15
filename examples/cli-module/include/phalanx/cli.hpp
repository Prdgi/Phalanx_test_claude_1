#pragma once

#include <istream>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>

#include "phalanx/instance.hpp"

/// An example module that lets a person submit commands from a command line and see what
/// became of them. It is an ordinary module: it submits through its handle and learns each
/// command's outcome from an observer, like any other module could.
///
/// A line is `<path> [payload]`: the first word is the path, and the rest of the line, if any,
/// is the payload as text. The outcome shown is every module's `result` entry, then every
/// failure mark recorded before the Conclude stage.
namespace phalanx::cli {

/// The line that ends run().
inline constexpr std::string_view quit_line = "quit";

namespace detail {
struct CliState;
} // namespace detail

/// The CLI module, started in an instance under a name of the caller's choosing.
///
/// Must not outlive its instance. Not copyable.
class Cli {
public:
    /// Starts the CLI module in `instance` as `name`, permitted what `manifest` allows.
    ///
    /// Throws std::invalid_argument if the name is taken.
    explicit Cli(Instance& instance, std::string name = "cli", Manifest manifest = {});

    Cli(const Cli&) = delete;
    Cli& operator=(const Cli&) = delete;
    Cli(Cli&&) = delete;
    Cli& operator=(Cli&&) = delete;
    ~Cli();

    /// Submits the command one line describes, blocks until its stages have run, and returns
    /// its outcome as text, one line per result or failure mark. An empty line submits
    /// nothing and returns empty text. Must not be called from an observer.
    ///
    /// A command the instance never runs, as one handed over at stop, blocks forever.
    std::string submit_line(std::string_view line);

    /// Reads lines from `in` until it ends or a line is `quit`, writing each outcome to `out`
    /// after a `> ` echo of the line.
    void run(std::istream& in, std::ostream& out);

private:
    std::shared_ptr<detail::CliState> state_;
};

} // namespace phalanx::cli
