/*
 * The Phalanx C boundary: the stable, versioned surface a module crosses to reach the framework.
 *
 * Plain C, so that a module built separately, by another compiler or in another language, can
 * use it. No C++ type crosses it. Modules written in C++ use the wrapper in
 * phalanx/c/wrapper.hpp instead of calling it directly.
 *
 * The framework hands a module one function table, phalanx_api, and a handle on its module,
 * phalanx_module. The table has two surfaces:
 *
 * - The module surface registers and unregisters observers and submits commands.
 * - The command surface, used during an observer's call, reads the command, reads and writes
 *   context entries, attaches follow-ons, marks failure and reads metadata.
 *
 * Memory. The framework owns every payload, path, context entry and metadata string. Values
 * are immutable: a module never writes through a view, and the framework copies everything a
 * module passes in before the call returns. A view the command surface returns is valid only
 * until the observer's call returns, and an entry view only until that entry is written again.
 * A command handle is valid only during the observer's call it was passed to, on that call's
 * thread; afterwards every function returns PHALANX_EXPIRED for it.
 *
 * Versions. A module declares the boundary version it was built for, PHALANX_BOUNDARY_VERSION
 * as it read it here, when it opens the boundary; the framework refuses a version it does not
 * support. Any change to this file that is not purely additive at the end of phalanx_api bumps
 * the version. The surface list is expected to change while the framework is young.
 *
 * Errors. A function that can fail returns a phalanx_status. After a failure, last_error gives
 * a message for it, valid on the calling thread until the next call into the table.
 */
#ifndef PHALANX_C_PHALANX_H
#define PHALANX_C_PHALANX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The boundary version this header describes. */
#define PHALANX_BOUNDARY_VERSION 1u

/* A view of text, not necessarily null-terminated. data may be null only if size is 0. */
typedef struct phalanx_string {
    const char* data;
    size_t size;
} phalanx_string;

/* A view of bytes. data may be null only if size is 0. */
typedef struct phalanx_bytes {
    const void* data;
    size_t size;
} phalanx_bytes;

/* What a call returned. */
typedef int32_t phalanx_status;
#define PHALANX_OK 0
#define PHALANX_NOT_FOUND 1        /* No such entry, observer, failure or original context. */
#define PHALANX_INVALID_ARGUMENT 2 /* An empty name, a reserved path or a malformed view. */
#define PHALANX_LIMIT_REACHED 3    /* The follow-on chain is at its depth limit. */
#define PHALANX_MODULE_STOPPED 4   /* The module has begun stopping. */
#define PHALANX_EXPIRED 5          /* The command handle's observer call has returned. */
#define PHALANX_FAILED 6           /* Anything else; see last_error. */

/* The stages, in the order they run. */
typedef int32_t phalanx_stage;
#define PHALANX_STAGE_GATE 0
#define PHALANX_STAGE_PREPARE 1
#define PHALANX_STAGE_HANDLE 2
#define PHALANX_STAGE_CONCLUDE 3

/* The priorities, lowest first. */
typedef int32_t phalanx_priority;
#define PHALANX_PRIORITY_VERY_LOW 0
#define PHALANX_PRIORITY_LOW 1
#define PHALANX_PRIORITY_NORMAL 2
#define PHALANX_PRIORITY_HIGH 3
#define PHALANX_PRIORITY_VERY_HIGH 4
#define PHALANX_PRIORITY_IMMEDIATE 5

/* Why a submission was refused. */
typedef int32_t phalanx_refusal;
#define PHALANX_REFUSAL_STOPPING 0
#define PHALANX_REFUSAL_RESERVED_PATH 1
#define PHALANX_REFUSAL_QUEUE_FULL 2
#define PHALANX_REFUSAL_MODULE_STOPPED 3

/* Which context a command-surface read looks in. */
typedef int32_t phalanx_scope;
#define PHALANX_SCOPE_COMMAND 0  /* The command's own context. */
#define PHALANX_SCOPE_ORIGINAL 1 /* A follow-on's read-only copy of its original's context. */

/* A handle on one running module, owned by the framework; release it with release_module. It
 * must not outlive its instance. Once the module stops, the handle submits and registers
 * nothing more. */
typedef struct phalanx_module phalanx_module;

/* A handle on the command an observer is processing, valid only during that call. */
typedef struct phalanx_command {
    uint64_t token;
} phalanx_command;

/* A command's metadata. Its strings are views, valid only during the observer's call. */
typedef struct phalanx_metadata {
    uint64_t id;
    phalanx_string submitter;
    phalanx_priority requested_priority;
    phalanx_priority priority;
    phalanx_string serial_key; /* Empty for no key. */
    int32_t is_follow_on;      /* Nonzero if follows holds the original command's id. */
    uint64_t follows;
    uint64_t follow_on_depth;
} phalanx_metadata;

/* One failure mark. Its strings are views, valid only during the observer's call. */
typedef struct phalanx_failure {
    phalanx_string module;
    phalanx_stage stage;
    phalanx_string path;
    phalanx_string reason;
} phalanx_failure;

/* What submitting a command returned. */
typedef struct phalanx_submission {
    int32_t accepted;       /* Nonzero if the command was queued. */
    uint64_t id;            /* Meaningful only if accepted. */
    phalanx_refusal reason; /* Meaningful only if refused. */
} phalanx_submission;

/* An observer. It cannot throw across the boundary: it reports failure with mark_failure. */
typedef void (*phalanx_observer_fn)(void* user_data, phalanx_command command);

/* Releases an observer's user_data once the framework no longer calls the observer. */
typedef void (*phalanx_release_fn)(void* user_data);

/* An observer declared as plain data. Only the framework's copy outlives observe(). */
typedef struct phalanx_observer {
    phalanx_stage stage;
    phalanx_string path;
    phalanx_observer_fn call;
    void* user_data;
    phalanx_release_fn release; /* May be null. */
    const phalanx_string* run_before;
    size_t run_before_count;
    const phalanx_string* run_after;
    size_t run_after_count;
} phalanx_observer;

/* The framework's function table, as the boundary version in boundary_version defines it. */
typedef struct phalanx_api {
    uint32_t boundary_version;

    /* Module surface. */

    /* The module's name and version, valid until the handle is released. */
    phalanx_string (*module_name)(const phalanx_module* module);
    phalanx_string (*module_version)(const phalanx_module* module);
    /* Registers an observer and writes its id to id_out, which may be null. On success the
     * framework calls release once it will never call the observer again; on failure it never
     * calls release, and user_data stays the caller's. */
    phalanx_status (*observe)(phalanx_module* module, const phalanx_observer* observer,
                              uint64_t* id_out);
    /* Unregisters this module's observer id: PHALANX_NOT_FOUND if it has none by that id. */
    phalanx_status (*unobserve)(phalanx_module* module, uint64_t id);
    /* Submits a command and returns at once; refusals are reported in out, not the status. */
    phalanx_status (*submit)(phalanx_module* module, phalanx_string path, phalanx_bytes payload,
                             phalanx_priority priority, phalanx_string serial_key,
                             phalanx_submission* out);
    /* Releases the handle. The module keeps running, and its observers stay registered. */
    void (*release_module)(phalanx_module* module);

    /* Command surface. Every function returns PHALANX_EXPIRED for a handle whose call has
     * returned. */

    phalanx_status (*path)(phalanx_command command, phalanx_string* out);
    phalanx_status (*payload)(phalanx_command command, phalanx_bytes* out);
    phalanx_status (*metadata)(phalanx_command command, phalanx_metadata* out);
    /* Reads the entry name written by module: PHALANX_NOT_FOUND if there is none, or if scope
     * is PHALANX_SCOPE_ORIGINAL and the command is not a follow-on. */
    phalanx_status (*read_entry)(phalanx_command command, phalanx_scope scope,
                                 phalanx_string module, phalanx_string name, phalanx_bytes* out);
    /* Writes the entry name of the observer's own module, replacing any earlier value. */
    phalanx_status (*write_entry)(phalanx_command command, phalanx_string name,
                                  phalanx_bytes value);
    /* The number of failure marks in scope: PHALANX_NOT_FOUND as read_entry. */
    phalanx_status (*failure_count)(phalanx_command command, phalanx_scope scope, size_t* out);
    /* The failure mark at index in scope, oldest first. */
    phalanx_status (*failure_at)(phalanx_command command, phalanx_scope scope, size_t index,
                                 phalanx_failure* out);
    /* Attaches a follow-on, queued once after this command's Conclude stage. */
    phalanx_status (*attach_follow_on)(phalanx_command command, phalanx_string path,
                                       phalanx_bytes payload);
    /* Marks the observer as failed for reason, recorded once the observer returns. */
    phalanx_status (*mark_failure)(phalanx_command command, phalanx_string reason);

    /* A message for the last call on this thread that failed. */
    phalanx_string (*last_error)(void);
} phalanx_api;

/* Loadable modules.
 *
 * A module built as a shared library exports one function, named PHALANX_MANIFEST_SYMBOL, that
 * returns its manifest: what the module provides. The loader, not the library, decides what
 * the module is permitted to do, such as its priority ceiling.
 *
 * boundary_version is the first member of phalanx_manifest in every boundary version, so a
 * loader can read it before trusting the rest of the layout, and refuses a library built for a
 * version it does not support without reading further.
 *
 * The manifest and everything it points to must stay valid while the library is loaded. The
 * loader keeps the library loaded until the framework has released every observer it
 * registered from the manifest. */

/* The name of the function a loadable module exports. */
#define PHALANX_MANIFEST_SYMBOL "phalanx_module_manifest"

/* Marks the manifest function for export from a shared library. */
#if defined(_WIN32)
#define PHALANX_EXPORT __declspec(dllexport)
#elif defined(__GNUC__)
#define PHALANX_EXPORT __attribute__((visibility("default")))
#else
#define PHALANX_EXPORT
#endif

/* What a loadable module provides. */
typedef struct phalanx_manifest {
    uint32_t boundary_version; /* PHALANX_BOUNDARY_VERSION as the module read it. Always first. */
    phalanx_string name;       /* Unique within the instance; not empty. */
    phalanx_string version;    /* Free text. */
    /* Called once the module is accepted, before its observers are registered, with the table
     * its observers use for the command surface. May be null. */
    void (*connect)(const phalanx_api* api);
    const phalanx_observer* observers; /* Registered in this order. */
    size_t observer_count;
} phalanx_manifest;

/* The type of the exported manifest function. */
typedef const phalanx_manifest* (*phalanx_manifest_fn)(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PHALANX_C_PHALANX_H */
