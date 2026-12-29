/*
 * Nife.Neat native UI helper C ABI (version 1).
 *
 * The helper parses Neat XML markup and CSS directly and renders native
 * controls (GTK 3 on Linux, Win32 on Windows). It has no Nife.WebFrame
 * dependency. Only scalar integers, UTF-8 NUL-terminated strings, and
 * caller-owned byte buffers cross this boundary.
 */
#ifndef NEATUI_H
#define NEATUI_H

#include <stdint.h>

#if defined(_WIN32) || defined(__CYGWIN__)
#  if defined(NEATUI_BUILDING_LIBRARY)
#    define NEATUI_API __declspec(dllexport)
#  elif defined(NEATUI_STATIC)
#    define NEATUI_API
#  else
#    define NEATUI_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define NEATUI_API __attribute__((visibility("default")))
#else
#  define NEATUI_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define NEATUI_ABI_VERSION 1u

#define NEATUI_OK 0
#define NEATUI_ERROR_INVALID_ARGUMENT (-1)
#define NEATUI_ERROR_UNSUPPORTED (-2)
#define NEATUI_ERROR_LOAD (-3)
#define NEATUI_ERROR_POLICY (-4)
#define NEATUI_ERROR_BUFFER_TOO_SMALL (-5)
#define NEATUI_ERROR_INTERNAL (-6)

#define NEATUI_EVENT_HEADER_SIZE 16u
#define NEATUI_EVENT_MAX_SIZE 1024u
#define NEATUI_MESSAGE_MAX_SIZE 65536u
#define NEATUI_EVENT_LOAD_STARTED 1u
#define NEATUI_EVENT_LOAD_FINISHED 2u
#define NEATUI_EVENT_LOAD_FAILED 3u
#define NEATUI_EVENT_CLOSE_REQUESTED 4u
#define NEATUI_EVENT_HOST_ERROR 5u

NEATUI_API int32_t neatui_abi_version(void);
NEATUI_API uint64_t neatui_host_create(const char *title, int32_t width,
                                       int32_t height,
                                       const char *markup_path,
                                       const char *css_path);
NEATUI_API int32_t neatui_host_load(uint64_t host, const char *asset_path);
NEATUI_API int32_t neatui_host_wait(uint64_t host, int32_t timeout_ms);
NEATUI_API int32_t neatui_poll_event(uint64_t host, void *out,
                                     int32_t capacity);
NEATUI_API int32_t neatui_host_poll_message(uint64_t host, char *out,
                                            int32_t capacity);
NEATUI_API int32_t neatui_host_send_buffer(uint64_t host, const void *data,
                                           int32_t length);
NEATUI_API int32_t neatui_last_error(uint64_t host, char *out,
                                     int32_t capacity);
NEATUI_API int32_t neatui_metrics(uint64_t host, char *out,
                                  int32_t capacity);
NEATUI_API void neatui_host_destroy(uint64_t host);

#ifdef __cplusplus
}
#endif

#endif
