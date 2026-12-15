# Phalanx handoff brief

Written 2026-12-16 at the end of a claude.ai design session, for a Claude Code session to continue. Read `CONTEXT.md` (15 glossary terms) and `docs/adr/` (0001, 0002) first. This brief does not repeat them; it records the rest of the design, what was rejected, and what to do next.

## What we are building

Phalanx is a C++20 middleware framework that routes commands (path + payload + metadata) to observers supplied by modules. Everything else (time, network connections, identity, persistence, module loading) is a module.

The motivating use is the author's data-heavy, turn-based or auto-stepping games (for example a grand strategy game). Players reach the game server through a dedicated client, a website, or a command line (including bots and automation). Adding a new way to interact must only need a new module. The framework itself must stay use-case agnostic: keep game and market vocabulary out of its code, docs and glossary.

## State of the repo

- Branch `main`. Commits: `1ea6fae` (glossary and ADRs), `a7190ce` (CMake skeleton). This file is uncommitted.
- `cmake --preset msvc`, `cmake --build --preset msvc`, `ctest --preset msvc` configure, build and pass one Catch2 test. Catch2 v3.7.1 arrives via FetchContent. Warnings are errors in the presets. The Doxygen `docs` target is behind `PHALANX_BUILD_DOCS`.
- Placeholders (`.gitkeep` only): `include/phalanx/c`, `modules/module-manager`, `modules/instance-manager`, `host`, `examples/cli-module`, `tests/behaviour`.
- Environment: Windows with PowerShell, CMake 4.4.x, Visual Studio 2022 Build Tools (MSVC 19.44). Not installed: g++, Ninja, Doxygen, clang-format. The `gcc` preset is therefore untested. The build prints `'pwsh.exe' is not recognized`, which is untraced and does not affect results.

## Design decisions not captured elsewhere

### Commands and routing
- A command is path + payload + metadata. Path segments are literal only (no patterns). An observer applies to its whole subtree. "Exact only" is deferred under YAGNI. A command with no matching observer is not an error.
- The framework never interprets a payload. The format is a metadata tag. Only whole payloads are carried, with a configurable size limit and no streaming; large data is passed by reference.
- The framework stamps a unique id and the submitting module. The submitter sets its priority request, the format tag and an optional serial key. Other entries (such as caller identity) are agreed between modules. A follow-on inherits the original's metadata except the fresh id and submitter, and records the original's id.
- Submitting returns accepted or refused immediately and never blocks. On a full queue or shutdown, stop accepting, finish in-flight commands and hand the remainder to the core module to persist or drop.
- The framework emits its own commands (failures, module start and stop, queue refusals) under a reserved path prefix, so diagnostics are ordinary observers.

### Processing
- Commands wait in a queue taken by worker threads. Six priorities (Very Low, Low, Normal, High, Very High, Immediate), first-in-first-out within a priority. The submitter requests a priority and the framework clamps it to the module's manifest ceiling. Whoever spawns an instance sets the ceilings.
- One worker runs one command's observers one after another. Concurrency is across commands only. Parallel observers inside a stage may come later. Module state must be thread-safe, which is the module's job. A serial key stops same-key commands overlapping, but priority still decides queue position.
- Four fixed stages: Gate, Prepare, Handle, Conclude. Within a stage, ancestors run before descendants. Stage order outranks path depth. Modules cannot add stages.
- Observers cannot abort a command. They return a result, and the framework catches exceptions and records a failure mark (which observer, why). Later observers may check the mark.
- A separate context carries shared data. The original payload is read-only. Entries are named, scoped by the writing module, carried like payloads, and changeable only by the writer. A follow-on fires once, after all stages. Its context is seeded with read-only copies of the original's entries, and its payload is whatever the attaching observer set. By convention the entry `result` holds the main outcome. A fixed depth limit applies now; cycle detection is deferred.

### Modules and the C boundary
- A module has a unique name per instance and a version, plus a manifest. A reload replaces the old module and two versions never coexist. Hooks are start, stop and reload. Stop saves state and drains running commands, and reload gets the state back. There is no start-order guarantee between modules.
- An observer is declared as plain data (path, stage, optional run-before and run-after): in code for compiled-in modules, read from a manifest for loaded ones.
- Modules may be compiled in, loaded from libraries, or run as separate processes. A core module (`module-manager`) does the loading, so the framework stays platform and filesystem agnostic. Early on, helper functions registered as observers in the framework binary act as a pseudo-module for this.
- Loadable modules cross a small stable C boundary and declare the boundary version they were built for. The framework refuses unsupported versions. There are two surfaces. The module surface registers and unregisters observers and submits commands. The command surface reads and writes context entries, attaches follow-ons, marks failure and reads metadata. The surface list is expected to change. A C++ wrapper in the headers is used by compiled-in and loaded modules alike. The framework owns payload and context memory, values are immutable, and observers get views valid only during their call.
- Each stage re-resolves its observers when it starts. If an observer present at the start of a stage is gone before it runs, the command is marked failed ("observer unavailable") and carries on. Observers that already ran are never rerun. Retrying a missing observer's slot may come later.

### Instances and hosting
- An instance is a running copy of the framework with its own queue, workers and module set. Instances are in-process first, nestable to any depth and isolated. In-process isolation is logical, not a security boundary.
- A parent is the host of its child and presents itself to the child as a module, through the same framework class an embedding application uses. The child has no handle to its parent. The only way up is one observer that the parent's `instance-manager` registers in the child, and that module must reject malicious commands.
- Stopping a parent stops its children first. A child running as a separate process may outlive its parent, in which case the parent unregisters its observers from the child. The administration key for reconnection is deferred.
- A host creates the first instance, registers the core modules and submits one start command whose payload holds the startup description. The framework never reads files itself. This works for a standalone executable and for an embedding application alike.

## Rejected or deferred

Rejected:
- A framework with a built-in clock, timers, network connections or push delivery (ADR 0001).
- Game concepts, or any single market's vocabulary, inside the framework.
- Framework-owned identity or permissions.
- Locking payloads to JSON (almost all data will be JSON, but other formats are envisaged).
- Privileged administration observers inside one instance (ADR 0002).
- Observers that can abort a command, and observers that edit the payload in place.
- Merging all results into one follow-on payload (replaced by the seeded context).
- Path patterns or wildcards, module-defined stages, and two versions of one module loaded together.
- Timeouts, cancellation or streaming inside the framework.
- A separate glossary term for interface or adaptor modules, or for "administration instance".
- Crossing a plain C++ ABI between separately built libraries (replaced by the stable C boundary).
- Fixing the observer list at command start, and live weak references with retry, in favour of per-stage re-resolution.

Deferred:
- "Exact only" observers (YAGNI).
- The administration key, until instances run as separate processes.
- Retry of a missing observer's slot.
- Cycle detection for follow-on chains.
- Parallel observers within a stage.
- How many worlds one instance hosts (not relevant yet).

## Immediate next steps

1. Commit this brief.
2. Draft milestones and small issues. Suggested order, not yet agreed: single-threaded core (command, registry, stages, failure mark); queue, workers and priority; context and follow-ons; module lifecycle and manifest; the C boundary and loader; instances; the host.
3. Set up GitHub CI (MSVC and GCC, warnings as errors). The `gcc` preset needs g++ and Ninja, so check or adjust it. Check whether a remote exists first.
4. Optionally build a throwaway prototype of one command passing through the four stages, to test the design before committing to milestones.
5. Install Doxygen and clang-format when the docs and formatting work is needed.

## Working notes

- Keep answers concise. Number multi-step work, one bounded action per step, and confirm before anything destructive.
- For any new design question, use the grill-with-docs approach: put numbered questions with recommended answers, add each settled term to `CONTEXT.md` immediately (glossary only, no implementation detail), and write an ADR only when a decision is hard to reverse, surprising and a real trade-off.

## Suggested skills

- `grill-with-docs` and `domain-modeling`: continue the design and keep `CONTEXT.md` and the ADRs current.
- `to-tickets` and `to-spec`: turn the decisions into milestones and issues.
- `tdd`: write behaviour tests that read like the glossary, then implement.
- `prototype`: the throwaway one-command prototype.
- `implement`: build from the tickets once they exist.
