/*
 * Nife Installation Manager native helper C ABI (version 1, Linux).
 *
 * Frozen contract between the Nife.WebFrame manager app and
 * libnifeinstall.so. Only scalar integers, UTF-8 JSON strings, and
 * caller-owned byte buffers cross this boundary.
 */
#ifndef NIFEINSTALL_H
#define NIFEINSTALL_H

#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#  define NIFEINSTALL_API __attribute__((visibility("default")))
#elif defined(_WIN32)
#  define NIFEINSTALL_API __declspec(dllexport)
#else
#  define NIFEINSTALL_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define NIFEINSTALL_ABI_VERSION 1u
#define NIFEINSTALL_MESSAGE_MAX 262144
#define NIFEINSTALL_ERROR_INVALID_ARGUMENT (-1)
#define NIFEINSTALL_ERROR_INTERNAL (-2)
#define NIFEINSTALL_ERROR_UNKNOWN_HANDLE (-3)
#define NIFEINSTALL_ERROR_BUFFER_TOO_SMALL (-5)

/* Must equal NIFEINSTALL_ABI_VERSION (1). */
NIFEINSTALL_API uint32_t nifeinstall_abi_version(void);

/*
 * Create a manager handle and start its worker thread. `root_override`
 * (NULL/empty uses NIFE_INSTALL_ROOT, then $XDG_DATA_HOME/nife or
 * ~/.local/share/nife). Returns a nonzero opaque handle or 0 on failure;
 * failure text is available through nifeinstall_last_error(0, ...).
 */
NIFEINSTALL_API uint64_t nifeinstall_create(const char *root_override);

/*
 * Queue one UTF-8 JSON request object (length bytes, may omit trailing NUL).
 * Returns 0 when queued, negative error on invalid arguments or failure.
 */
NIFEINSTALL_API int32_t nifeinstall_send(uint64_t handle, const void *json,
                                         int32_t length);

/*
 * Dequeue one NUL-terminated JSON response/event into caller memory.
 * Returns bytes written excluding the NUL terminator (> 0), 0 when empty,
 * or -5 when capacity is too small (the message stays queued). The maximum
 * message size is NIFEINSTALL_MESSAGE_MAX (262144) bytes.
 */
NIFEINSTALL_API int32_t nifeinstall_poll(uint64_t handle, void *out,
                                         int32_t capacity);

/*
 * Copy the last error text for a handle (or thread-local startup error for
 * handle 0) as NUL-terminated UTF-8. Returns bytes excluding NUL, 0 when
 * none, or negative error (-5 when too small, with no partial text).
 */
NIFEINSTALL_API int32_t nifeinstall_last_error(uint64_t handle, void *out,
                                               int32_t capacity);

/*
 * Stop and join the worker thread, clear queues and temp state, and release
 * the handle. Invalid handles are ignored.
 */
NIFEINSTALL_API void nifeinstall_destroy(uint64_t handle);

#ifdef __cplusplus
}
#endif

#endif /* NIFEINSTALL_H */
