# Phalanx

A C++20 middleware framework that routes commands to observers. All functionality beyond routing is provided by modules plugged into it.

## Language

**Command**:
A path, a payload and metadata, passed into the framework, which routes it to the observers that handle it.
_Avoid_: Request, message, event

**Path**:
The address of a command, such as `/chat/say`, which decides which observers it reaches.
_Avoid_: Route, topic, name

**Payload**:
The data a command carries, which the framework conveys without interpreting.
_Avoid_: Body, arguments, message

**Observer**:
A handler that a module registers with the framework to handle a command.
_Avoid_: Handler, listener, service

**Follow-on command**:
A command an observer attaches to the original command it is processing, queued once after the original's stages finish, so that a reply or result is routed on as a new command. It inherits the original's metadata, records the original's id, and carries a read-only copy of the original's context. A fixed depth limit stops runaway chains.
_Avoid_: Callback, response, reply

**Module**:
A unit of functionality that provides one or more observers, and may pass commands into the framework. It has a name unique within its instance and a version, and the framework calls its hooks when it starts, stops and reloads. Stopping waits for its running observers to finish and keeps the state it saves; reloading replaces it with a new version that gets that state back, so two versions never run at once.
_Avoid_: Plugin, component, extension, adaptor

**Boundary version**:
The version of the stable C surface a module was built against, which the module declares when it connects and the framework refuses if it does not support it. Compiled-in and loaded modules alike reach the framework through this surface, by way of a C++ wrapper.
_Avoid_: ABI version, API level, plugin version

**Core module**:
A module that ships with the framework to provide its essential services, such as managing other modules.
_Avoid_: Built-in, system module

**Stage**:
A named step of command processing, ordered by the framework, in which the observers matching a command run. The four stages, in order, are Gate (permission checks), Prepare (transforming the command), Handle (the main work) and Conclude (logging and audit).
_Avoid_: Phase, layer, step

**Context**:
The shared store, separate from the payload, that observers read and write while a command is processed, carrying results and any failure mark to follow-on commands. Its entries are named and scoped by the module that wrote them, and only that module can change them; by convention the entry `result` holds the main outcome.
_Avoid_: State, session, environment

**Failure mark**:
A record, kept with a command while it is processed, that one of its observers failed, naming that observer and why, so that later observers can check it. An observer gets one by throwing or by marking its own failure.
_Avoid_: Error, fault, exception

**Manifest**:
A module's declarative description of what it provides to the framework and what it is permitted to do, such as the highest priority it may request.
_Avoid_: Config, descriptor, metadata

**Priority**:
The level, from Very Low through Low, Normal, High and Very High to Immediate, that decides where a command waits in the queue.
_Avoid_: Urgency, weight, rank

**Instance**:
A running copy of the framework with its own set of registered modules.
_Avoid_: Server, node, host

**Metadata**:
The entries a command carries beside its payload, some stamped by the framework (the submitting module, a unique id) and some set by the submitter (its priority request, the payload's format).
_Avoid_: Headers, envelope, attributes

**Serial key**:
A metadata entry that makes commands sharing the same key run one at a time.
_Avoid_: Lock, channel, session

**Host**:
Whatever creates an instance, whether an executable, an embedding application or a parent instance, and takes part in it as a module.
_Avoid_: Launcher, runtime, main

**Diagnostic**:
A command the framework submits itself under a reserved path prefix to report something it observed, such as a failure mark or a refused submission, so that ordinary observers can handle it.
_Avoid_: Event, alert, log entry

**Startup description**:
The text a host passes as the payload of the one start command it submits to its first instance, saying which modules to start, so that the framework never reads a file itself.
_Avoid_: Config file, boot script, launch settings

**Handover**:
The commands still waiting when an instance stops, which it gives to a core module to persist or drop instead of running them, so that no accepted command is lost.
_Avoid_: Leftovers, backlog, dead letters
