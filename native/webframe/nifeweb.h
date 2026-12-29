/*
 * Nife.WebFrame native helper C ABI (version 3).
 *
 * Frozen contract between Nife extern declarations and the native helper
 * library (libnifeweb.so on Linux, nifeweb.dll on Windows). Only scalar
 * integers, UTF-8 NUL-terminated input strings, and caller-owned byte
 * buffers cross this boundary. No callbacks, aggregates, or helper-owned
 * pointers are returned.
 *
 * Version 2 added the minimal JS <-> host message bridge. Version 3 adds
 * window title/decorations and native window control operations while keeping
 * all version 1 and 2 entry points and semantics unchanged.
 */
#ifndef NIFEWEB_H
#define NIFEWEB_H

#include <stdint.h>

#if defined(_WIN32) || defined(__CYGWIN__)
#  if defined(NIFEWEB_BUILDING_LIBRARY)
#    define NIFEWEB_API __declspec(dllexport)
#  elif defined(NIFEWEB_STATIC)
#    define NIFEWEB_API
#  else
#    define NIFEWEB_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define NIFEWEB_API __attribute__((visibility("default")))
#else
#  define NIFEWEB_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define NIFEWEB_ABI_VERSION 3u

/* Return codes (non-positive i32 values). */
#define NIFEWEB_OK 0
#define NIFEWEB_ERROR_INVALID_ARGUMENT (-1)
#define NIFEWEB_ERROR_UNSUPPORTED (-2)
#define NIFEWEB_ERROR_PACK (-3)
#define NIFEWEB_ERROR_POLICY (-4)
#define NIFEWEB_ERROR_BUFFER_TOO_SMALL (-5)
#define NIFEWEB_ERROR_INTERNAL (-6)

/*
 * Pollable event frame wire format (little-endian, shared with Nife):
 *   u32 total_size   (>= 16, <= 1024, includes this 16-byte header)
 *   u16 kind
 *   u16 flags        (0 in phase 1)
 *   u64 request_id   (0 for unsolicited phase 1 events)
 *   u8  payload[total_size - 16]
 * No asset bytes are ever placed in an event frame.
 */
#define NIFEWEB_EVENT_HEADER_SIZE 16u
#define NIFEWEB_EVENT_MAX_SIZE 1024u
#define NIFEWEB_MESSAGE_MAX_SIZE 65536u
#define NIFEWEB_EVENT_LOAD_STARTED 1u
#define NIFEWEB_EVENT_LOAD_FINISHED 2u
#define NIFEWEB_EVENT_LOAD_FAILED 3u
#define NIFEWEB_EVENT_CLOSE_REQUESTED 4u
#define NIFEWEB_EVENT_HOST_ERROR 5u

/* Must equal NIFEWEB_ABI_VERSION (3). */
NIFEWEB_API int32_t nifeweb_abi_version(void);

/*
 * Validate args, open/validate/map the read-only asset pack, create the
 * window and WebView. Returns an opaque nonzero handle on success, or 0 on
 * failure; the thread-local error text is available via nifeweb_last_error(0, ...).
 */
NIFEWEB_API uint64_t nifeweb_host_create(const char *title, int32_t width,
                                         int32_t height,
                                         const char *pack_path);

/*
 * Load a canonical relative asset path that exists in the pack as
 * nife://app/<asset_path>. Returns 0 on success, negative error otherwise.
 */
NIFEWEB_API int32_t nifeweb_host_load(uint64_t host, const char *asset_path);

/*
 * Event-driven wait on the helper main loop. Returns 1 when activity/events
 * are pending, 0 on timeout, negative on error.
 */
NIFEWEB_API int32_t nifeweb_host_wait(uint64_t host, int32_t timeout_ms);

/*
 * Write one event frame into caller-owned memory (up to capacity bytes).
 * Returns bytes written (> 0), 0 when no event is pending, or a negative
 * error (-5 if capacity is too small; the frame is left queued).
 */
NIFEWEB_API int32_t nifeweb_poll_event(uint64_t host, void *out,
                                       int32_t capacity);

/*
 * Write NUL-terminated UTF-8 error text into caller-owned memory. With
 * host == 0 returns the thread-local last startup error. Returns bytes
 * written excluding the NUL, or negative error. Always NUL-terminates when
 * capacity > 0 (and returns -5 without a partial string if it does not fit).
 */
NIFEWEB_API int32_t nifeweb_last_error(uint64_t host, char *out,
                                       int32_t capacity);

/*
 * Write deterministic UTF-8 JSON metrics into caller-owned memory. Returns
 * bytes written excluding the NUL, or negative error (-5 if too small).
 */
NIFEWEB_API int32_t nifeweb_metrics(uint64_t host, char *out,
                                    int32_t capacity);

/*
 * Pop one UTF-8 message sent by page JS via window.nife.send(message) into
 * caller-owned memory, NUL-terminated. Message length is 1..65536 bytes.
 * Returns bytes written excluding the NUL (> 0), 0 when no message is
 * pending, or a negative error. If capacity cannot hold the NUL-terminated
 * message (-5), the message stays queued. capacity == 0 with a pending
 * message returns -5. Null out, negative capacity, or invalid host returns
 * -1. The helper queue is bounded (64 messages / 2 MiB); excess messages are
 * dropped.
 */
NIFEWEB_API int32_t nifeweb_host_poll_message(uint64_t host, char *out,
                                              int32_t capacity);

/*
 * Send a UTF-8 string of 0..65536 bytes to page JS as
 * window.nife.onmessage(message). Returns 0 when queued for evaluation or a
 * negative error: -1 for null data, invalid length, invalid UTF-8/NUL bytes,
 * or invalid host; -6 when no loaded page is available or the in-flight
 * limit (64 messages / 2 MiB) is reached. Messages sent
 * before a page has finished loading or after close/destroy are rejected.
 */
NIFEWEB_API int32_t nifeweb_host_send_buffer(uint64_t host, const void *data,
                                             int32_t length);

/*
 * Set whether the window uses system decorations: 1 = system title bar and
 * borders, 0 = frameless/custom title bar. Invalid handles, closed hosts, or
 * decorations other than 0/1 return -1; success returns 0.
 */
NIFEWEB_API int32_t nifeweb_window_set_decorations(uint64_t host,
                                                   int32_t decorations);

/*
 * Set the native window title from a UTF-8 string (up to 4096 bytes, no NUL).
 * Invalid handles or titles return -1; success returns 0.
 */
NIFEWEB_API int32_t nifeweb_window_set_title(uint64_t host,
                                             const char *title);

/*
 * Minimize the window. Invalid handles return -1; success returns 0.
 */
NIFEWEB_API int32_t nifeweb_window_minimize(uint64_t host);

/*
 * Toggle the window between maximized and restored. Invalid handles return
 * -1; success returns 0.
 */
NIFEWEB_API int32_t nifeweb_window_toggle_maximize(uint64_t host);

/*
 * Begin a native window move drag (for a custom title bar). Invalid handles
 * return -1; success returns 0.
 */
NIFEWEB_API int32_t nifeweb_window_begin_move(uint64_t host);

/*
 * Queue a CLOSE_REQUESTED event and hide the window without destroying the
 * host handle, matching the native window close path. Invalid handles return
 * -1; success returns 0. Repeated requests are idempotent.
 */
NIFEWEB_API int32_t nifeweb_window_request_close(uint64_t host);

/*
 * Begin a native window resize drag. Edge codes: 0 left, 1 right, 2 top,
 * 3 bottom, 4 top-left, 5 top-right, 6 bottom-left, 7 bottom-right.
 * Invalid handles or edges return -1; success returns 0.
 */
NIFEWEB_API int32_t nifeweb_window_begin_resize(uint64_t host, int32_t edge);

/*
 * Destroy the window/view, unmap the pack, release queues and unregister the
 * handle. Idempotent for a live handle; invalid handles are ignored.
 */
NIFEWEB_API void nifeweb_host_destroy(uint64_t host);

#ifdef __cplusplus
}
#endif

#endif /* NIFEWEB_H */
