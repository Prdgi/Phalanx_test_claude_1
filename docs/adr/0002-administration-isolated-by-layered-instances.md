# Administration is isolated by layering instances

Administration (managing modules and managing instances) is kept apart from the modules it manages by layering framework instances rather than by giving some observers special standing inside one instance. An administration instance, built from the module-management and instance-management modules, spawns a child instance in which the general modules run. The parent presents itself to the child as an ordinary module, exactly as an embedding application would. The child has no handle to its parent, and the only channel upward is an observer that the parent's instance-management module registers in the child, which is responsible for rejecting injected or malicious commands. We chose this over privileged observers inside a single instance because it keeps privilege out of the framework: instances differ only in which modules are registered, and the highest priority a module may use comes from its manifest, set by whoever spawned the instance.

## Consequences

Isolation between in-process instances is logical, not a security boundary; a real boundary arrives later when a module bridges two instances across processes. How an administration instance reconnects to a child that outlives it as a separate process (for example, with an administration key given at spawn) is deferred until instances run as separate processes.
