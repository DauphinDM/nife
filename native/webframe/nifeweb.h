/*
 * Nife.WebFrame phase 1 native helper C ABI (version 1).
 *
 * Frozen contract between Nife extern declarations and the native helper
 * library (libnifeweb.so on Linux, nifeweb.dll on Windows). Only scalar
 * integers, UTF-8 NUL-terminated input strings, and caller-owned byte
 * buffers cross this boundary. No callbacks, aggregates, or helper-owned
 * pointers are returned.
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

#define NIFEWEB_ABI_VERSION 1u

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
#define NIFEWEB_EVENT_LOAD_STARTED 1u
#define NIFEWEB_EVENT_LOAD_FINISHED 2u
#define NIFEWEB_EVENT_LOAD_FAILED 3u
#define NIFEWEB_EVENT_CLOSE_REQUESTED 4u
#define NIFEWEB_EVENT_HOST_ERROR 5u

/* Must equal NIFEWEB_ABI_VERSION (1). */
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
 * Destroy the window/view, unmap the pack, release queues and unregister the
 * handle. Idempotent for a live handle; invalid handles are ignored.
 */
NIFEWEB_API void nifeweb_host_destroy(uint64_t host);

#ifdef __cplusplus
}
#endif

#endif /* NIFEWEB_H */
