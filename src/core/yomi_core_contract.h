// Copy of the C ABI of the Rust core from DESIGN.md section 4. Used only while rust/include/
// yomi_core.h does not exist; the build switches to the real header as soon as it appears.
#ifndef YOMI_CORE_H
#define YOMI_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void yomi_init(const char *data_dir, const char *cacert_path_or_null);
uint64_t yomi_request(const char *json_cmd);  // async, runs on a core pool, returns id > 0
char *yomi_poll(uint64_t id);                 // NULL while pending; else result JSON (caller frees)
void yomi_cancel(uint64_t id);                // result is dropped; in-flight HTTP aborts if possible
char *yomi_call(const char *json_cmd);        // sync, for cheap local commands only
void yomi_free(char *s);
bool yomi_http_shutdown(uint32_t timeout_ms);  // quitting: abort all HTTP, wait until none runs

#ifdef __cplusplus
}
#endif

#endif
