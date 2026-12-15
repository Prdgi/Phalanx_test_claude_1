/* A module written in plain C against the C boundary alone. Compiled as C, so the boundary
 * header cannot carry a C++ type. */

#include <string.h>

#include "phalanx/c/phalanx.h"

static const phalanx_api* api;

static phalanx_string text(const char* value) {
    phalanx_string result;
    result.data = value;
    result.size = strlen(value);
    return result;
}

/* The last command handle the observer received, kept to show that it expires. */
phalanx_command c_module_last_command;

/* What reading the previous call's handle returned during the latest call. */
phalanx_status c_module_stale_status = PHALANX_OK;

/* Echoes the payload into its "echo" entry, and marks a failure for the payload "fail". */
static void echo(void* user_data, phalanx_command command) {
    phalanx_bytes payload;
    phalanx_bytes value;
    phalanx_metadata metadata;
    phalanx_string stale_path;
    (void)user_data;
    if (c_module_last_command.token != 0) {
        c_module_stale_status = api->path(c_module_last_command, &stale_path);
    }
    c_module_last_command = command;
    if (api->payload(command, &payload) != PHALANX_OK ||
        api->metadata(command, &metadata) != PHALANX_OK) {
        return;
    }
    api->write_entry(command, text("echo"), payload);
    value.data = metadata.submitter.data;
    value.size = metadata.submitter.size;
    api->write_entry(command, text("submitter"), value);
    if (payload.size == 4 && memcmp(payload.data, "fail", 4) == 0) {
        api->mark_failure(command, text("asked to fail"));
    }
}

/* How many times the framework released the observer's user data. */
int c_module_releases;

static void release(void* user_data) {
    (void)user_data;
    ++c_module_releases;
}

/* Registers the echo observer on /echo in Handle. Returns its id, or 0 on failure. */
uint64_t c_module_install(const phalanx_api* table, phalanx_module* module) {
    phalanx_observer observer;
    uint64_t id = 0;
    api = table;
    memset(&observer, 0, sizeof observer);
    observer.stage = PHALANX_STAGE_HANDLE;
    observer.path = text("/echo");
    observer.call = echo;
    observer.release = release;
    if (api->observe(module, &observer, &id) != PHALANX_OK) {
        return 0;
    }
    return id;
}

/* Submits payload on /echo. Returns nonzero if accepted. */
int c_module_submit(phalanx_module* module, const char* payload) {
    phalanx_bytes bytes;
    phalanx_submission submission;
    bytes.data = payload;
    bytes.size = strlen(payload);
    if (api->submit(module, text("/echo"), bytes, PHALANX_PRIORITY_NORMAL, text(""), &submission) !=
        PHALANX_OK) {
        return 0;
    }
    return submission.accepted;
}
