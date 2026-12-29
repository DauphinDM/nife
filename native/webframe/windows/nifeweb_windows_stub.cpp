/*
 * Nife.WebFrame unsupported helper stub (ABI version 3).
 *
 * Used for the Windows nifeweb.dll build (no WebView2 SDK/runtime in phase
 * 2) and as the Linux fallback when WebKitGTK 4.1/GTK 3 development files
 * are unavailable. Exports the frozen nifeweb_* C ABI (including the phase 2
 * message bridge symbols) with clean unsupported results; it never links
 * WebView2 or opens a window.
 */
#ifndef NIFEWEB_BUILDING_LIBRARY
#define NIFEWEB_BUILDING_LIBRARY 1
#endif

#include "nifeweb.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace {

#if defined(_WIN32) || defined(__CYGWIN__)
constexpr std::string_view kUnsupportedMessage =
    "WebView2 SDK/runtime unavailable in this build";
#else
constexpr std::string_view kUnsupportedMessage =
    "WebKitGTK 4.1 unavailable in this build";
#endif

thread_local const char *g_last_startup_error = "";

std::int32_t writeText(std::string_view text, char *out,
                       std::int32_t capacity) {
    if (out == nullptr || capacity < 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    if (capacity == 0) {
        return NIFEWEB_ERROR_BUFFER_TOO_SMALL;
    }
    out[0] = '\0';
    if (text.size() + 1 > static_cast<std::size_t>(capacity)) {
        return NIFEWEB_ERROR_BUFFER_TOO_SMALL;
    }
    if (!text.empty()) {
        std::memcpy(out, text.data(), text.size());
    }
    out[text.size()] = '\0';
    return static_cast<std::int32_t>(text.size());
}

} // namespace

extern "C" NIFEWEB_API std::int32_t nifeweb_abi_version(void) {
    return static_cast<std::int32_t>(NIFEWEB_ABI_VERSION);
}

extern "C" NIFEWEB_API std::uint64_t
nifeweb_host_create(const char *title, std::int32_t width, std::int32_t height,
                    const char *pack_path) {
    (void)title;
    (void)width;
    (void)height;
    (void)pack_path;
    g_last_startup_error = kUnsupportedMessage.data();
    return 0;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_host_load(std::uint64_t host, const char *asset_path) {
    if (host == 0 || asset_path == nullptr) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    return NIFEWEB_ERROR_UNSUPPORTED;
}

extern "C" NIFEWEB_API std::int32_t nifeweb_host_wait(std::uint64_t host,
                                                      std::int32_t timeout_ms) {
    if (host == 0 || timeout_ms < 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    return NIFEWEB_ERROR_UNSUPPORTED;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_poll_event(std::uint64_t host, void *out, std::int32_t capacity) {
    if (host == 0 || out == nullptr || capacity < 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    return NIFEWEB_ERROR_UNSUPPORTED;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_last_error(std::uint64_t host, char *out, std::int32_t capacity) {
    if (out == nullptr || capacity < 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    if (capacity > 0) {
        out[0] = '\0';
    }
    if (host != 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    if (capacity == 0) {
        return NIFEWEB_ERROR_BUFFER_TOO_SMALL;
    }
    return writeText(std::string_view(g_last_startup_error), out, capacity);
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_metrics(std::uint64_t host, char *out, std::int32_t capacity) {
    if (out == nullptr || capacity < 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    if (capacity > 0) {
        out[0] = '\0';
    }
    if (host == 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    return NIFEWEB_ERROR_UNSUPPORTED;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_host_poll_message(std::uint64_t host, char *out,
                          std::int32_t capacity) {
    if (host == 0 || out == nullptr || capacity < 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    if (capacity > 0) {
        out[0] = '\0';
    }
    return NIFEWEB_ERROR_UNSUPPORTED;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_host_send_buffer(std::uint64_t host, const void *data,
                         std::int32_t length) {
    if (host == 0 || data == nullptr || length < 0 ||
        length > static_cast<std::int32_t>(NIFEWEB_MESSAGE_MAX_SIZE)) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    return NIFEWEB_ERROR_UNSUPPORTED;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_set_decorations(std::uint64_t host, std::int32_t decorations) {
    (void)host;
    (void)decorations;
    return NIFEWEB_ERROR_INVALID_ARGUMENT;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_set_title(std::uint64_t host, const char *title) {
    (void)host;
    (void)title;
    return NIFEWEB_ERROR_INVALID_ARGUMENT;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_minimize(std::uint64_t host) {
    (void)host;
    return NIFEWEB_ERROR_INVALID_ARGUMENT;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_toggle_maximize(std::uint64_t host) {
    (void)host;
    return NIFEWEB_ERROR_INVALID_ARGUMENT;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_begin_move(std::uint64_t host) {
    (void)host;
    return NIFEWEB_ERROR_INVALID_ARGUMENT;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_request_close(std::uint64_t host) {
    (void)host;
    return NIFEWEB_ERROR_INVALID_ARGUMENT;
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_begin_resize(std::uint64_t host, std::int32_t edge) {
    (void)host;
    (void)edge;
    return NIFEWEB_ERROR_INVALID_ARGUMENT;
}

extern "C" NIFEWEB_API void nifeweb_host_destroy(std::uint64_t host) {
    (void)host;
}
