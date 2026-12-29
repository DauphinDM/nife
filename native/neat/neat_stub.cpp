#ifndef NEATUI_BUILDING_LIBRARY
#define NEATUI_BUILDING_LIBRARY 1
#endif

#include "neatui.h"

#include <cstdio>
#include <cstring>

namespace {
thread_local char g_error[256] = "Neat native backend unavailable";
std::int32_t writeText(const char *text, char *out, std::int32_t capacity) {
    if (!out || capacity < 0) return NEATUI_ERROR_INVALID_ARGUMENT;
    if (capacity == 0) return NEATUI_ERROR_BUFFER_TOO_SMALL;
    out[0] = 0;
    const std::size_t length = std::strlen(text);
    if (length + 1 > static_cast<std::size_t>(capacity)) return NEATUI_ERROR_BUFFER_TOO_SMALL;
    std::memcpy(out, text, length + 1);
    return static_cast<std::int32_t>(length);
}
} // namespace

extern "C" {
int32_t neatui_abi_version(void) { return static_cast<int32_t>(NEATUI_ABI_VERSION); }
uint64_t neatui_host_create(const char *, int32_t, int32_t, const char *, const char *) {
    std::snprintf(g_error, sizeof(g_error), "Neat native backend unavailable (built without GTK 3)");
    return 0;
}
int32_t neatui_host_load(uint64_t, const char *) { return NEATUI_ERROR_UNSUPPORTED; }
int32_t neatui_host_wait(uint64_t, int32_t) { return NEATUI_ERROR_UNSUPPORTED; }
int32_t neatui_poll_event(uint64_t, void *, int32_t) { return NEATUI_ERROR_UNSUPPORTED; }
int32_t neatui_host_poll_message(uint64_t, char *, int32_t) { return NEATUI_ERROR_UNSUPPORTED; }
int32_t neatui_host_send_buffer(uint64_t, const void *, int32_t) { return NEATUI_ERROR_UNSUPPORTED; }
int32_t neatui_last_error(uint64_t, char *out, int32_t capacity) { return writeText(g_error, out, capacity); }
int32_t neatui_metrics(uint64_t, char *out, int32_t capacity) { return writeText("{\"abi_version\":1,\"native\":\"stub\"}", out, capacity); }
void neatui_host_destroy(uint64_t) {}
}
