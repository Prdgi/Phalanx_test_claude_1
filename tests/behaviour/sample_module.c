/* A loadable module in plain C, built as a shared library and loaded by module-manager. It
 * links nothing from Phalanx: it reads only the boundary header and the table it is handed.
 *
 * Variants, chosen at build time, exercise the loader's refusals:
 * - SAMPLE_BOUNDARY_VERSION: the boundary version it declares.
 * - SAMPLE_NO_MANIFEST: exports no manifest function.
 * - SAMPLE_BROKEN_OBSERVER: also declares an observer with no function. */

#include <string.h>

#include "phalanx/c/phalanx.h"

#ifndef SAMPLE_BOUNDARY_VERSION
#define SAMPLE_BOUNDARY_VERSION PHALANX_BOUNDARY_VERSION
#endif

#ifndef SAMPLE_NO_MANIFEST

static const phalanx_api* api;

static phalanx_string text(const char* value) {
    phalanx_string result;
    result.data = value;
    result.size = strlen(value);
    return result;
}

static void connect(const phalanx_api* table) {
    api = table;
}

/* Gate: notes that it saw the command. */
static void gate(void* user_data, phalanx_command command) {
    phalanx_bytes seen;
    (void)user_data;
    seen.data = "yes";
    seen.size = 3;
    api->write_entry(command, text("gate"), seen);
}

/* Handle: writes "hello <payload>" as its result. */
static void greet(void* user_data, phalanx_command command) {
    char buffer[128] = "hello ";
    const size_t prefix = 6;
    phalanx_bytes payload;
    phalanx_bytes result;
    (void)user_data;
    if (api->payload(command, &payload) != PHALANX_OK || payload.size > sizeof buffer - prefix) {
        api->mark_failure(command, text("payload unreadable or too long"));
        return;
    }
    if (payload.size != 0) {
        memcpy(buffer + prefix, payload.data, payload.size);
    }
    result.data = buffer;
    result.size = prefix + payload.size;
    api->write_entry(command, text("result"), result);
}

static const phalanx_observer observers[] = {
    {PHALANX_STAGE_GATE, {"/greet", 6}, gate, NULL, NULL, NULL, 0, NULL, 0},
    {PHALANX_STAGE_HANDLE, {"/greet", 6}, greet, NULL, NULL, NULL, 0, NULL, 0},
#ifdef SAMPLE_BROKEN_OBSERVER
    {PHALANX_STAGE_HANDLE, {"/greet", 6}, NULL, NULL, NULL, NULL, 0, NULL, 0},
#endif
};

static const phalanx_manifest manifest = {
    SAMPLE_BOUNDARY_VERSION,
    {"sample", 6},
    {"1.0.0", 5},
    connect,
    observers,
    sizeof observers / sizeof observers[0],
};

PHALANX_EXPORT const phalanx_manifest* phalanx_module_manifest(void) {
    return &manifest;
}

#else

/* Something exported, so the library is valid but has no manifest. */
PHALANX_EXPORT int sample_without_manifest(void) {
    return 0;
}

#endif
