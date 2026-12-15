# The framework routes commands and nothing else; everything else is a module

Phalanx only routes commands to observers. It has no knowledge of any particular use case and no built-in clock, network connections, identity or permissions, and it is strictly request/response: anything that needs to reach a user or a timer-driven process does so by passing a command into the framework. Each of those capabilities is provided by a module, including the management of modules themselves, which a core module provides. We chose this over a framework with built-in scheduling and push delivery so that Phalanx stays small, remains agnostic of its running environment, and can serve any use case rather than a single market.

## Consequences

Anyone building on Phalanx must supply or pick modules for time, connections and identity. Nothing in the framework or its documentation may assume a particular domain.
