/* REP ABI 4 storage service, major 1 (REP_SVC_STORAGE), minor 0.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * Private files of the application in a flat namespace (docs/device-services.md
 * section 12.12). Every call is an operation (section 8.2): the name and the
 * data to write are copied at the call, the work runs on the storage worker,
 * and one REP_EVENT_COMPLETED event carries the final status and a
 * rep_storage_completion_t. Pointer arguments are borrowed for the call only
 * (section 10.1) and may point into the callback's stack.
 *
 * Names: 1..REP_STORAGE_NAME_MAX-1 bytes of [A-Za-z0-9._-], not starting with
 * '.', no '/' (directories are a later minor). A read or write moves at most
 * REP_STORAGE_IO_MAX bytes. A write replaces the whole file atomically: after
 * a power loss the file holds either the old or the new contents.
 *
 * Completion status: REP_OK; REP_ERR_UNAVAILABLE (no such file, or storage
 * not mounted); REP_ERR_LIMIT (the per-application quota or file count would
 * be exceeded; nothing changed); REP_ERR_CANCELLED; REP_ERR_IO.
 *
 * Stop (section 8.3): writes and removes accepted before STOP and not
 * cancelled still run after the instance ended; reads are dropped. on_stop
 * and on_destroy may still call write and remove: the call returns REP_OK
 * with *out_operation 0, and the job runs detached. No completion reaches an
 * ended instance, so it cannot learn a detached result: such a write is
 * durable only once the worker finishes it. A reset or power loss before then
 * leaves the old file, and a failure (quota, I/O) is only logged. The system
 * does not update or sleep, and restarts only after a bounded wait, while such
 * jobs are pending. Closing an unfinished write's handle does not undo it:
 * cancel it first. */
#ifndef REP_REP4_STORAGE_H
#define REP_REP4_STORAGE_H
#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

#define REP_STORAGE_NAME_MAX 32U /* bytes including the terminating NUL */
/* Contract (D9): every major-1 firmware accepts reads and writes of up to
 * this many bytes. A later minor may accept more (a compatible widening,
 * §3.4); it never accepts less. */
#define REP_STORAGE_IO_MAX 4096U

/* Event data of the completion (payload_length 8). */
typedef struct {
    uint32_t bytes;     /* read: bytes available through result(); write: bytes written */
    uint32_t file_size; /* the file's size after the operation; 0 when it is absent */
} rep_storage_completion_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_STORAGE, major 1 */
    /* Reads up to length bytes from offset. REP_ERR_INVALID for a bad name
     * or length 0 or above REP_STORAGE_IO_MAX; REP_ERR_BUSY when the worker's
     * queue is full; REP_ERR_LIMIT when no operation can be admitted;
     * REP_ERR_UNAVAILABLE when the application has no private storage. */
    int32_t (*read)(uint32_t instance, const char *name, uint32_t offset, uint32_t length,
                    rep_handle_t *out_operation);
    /* Replaces the file with length bytes (0 makes it empty). Errors as read. */
    int32_t (*write)(uint32_t instance, const char *name, const void *data, uint32_t length,
                     rep_handle_t *out_operation);
    /* Removes the file; REP_ERR_UNAVAILABLE in the completion when absent. */
    int32_t (*remove)(uint32_t instance, const char *name, rep_handle_t *out_operation);
    /* A request (section 8.2): the completion still comes, exactly once, with
     * REP_ERR_CANCELLED or with the result that won the race. */
    int32_t (*cancel)(uint32_t instance, rep_handle_t operation);
    /* After the completion of a read: copies up to capacity bytes of the
     * data from offset and stores the number copied. REP_ERR_BUSY before the
     * completion was posted; REP_ERR_STALE for a handle that is not a live
     * operation of this service; REP_ERR_INVALID for a write or remove, a
     * failed read, or an offset beyond the data. The data stays until the
     * handle is closed. */
    int32_t (*result)(uint32_t instance, rep_handle_t operation, uint32_t offset, void *buffer,
                      uint32_t capacity, uint32_t *out_length);
} rep_storage_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_storage_completion_t) == 8, "storage completion");
REP_STATIC_ASSERT(sizeof(rep_storage_completion_t) <= REP_EVENT_DATA_SIZE, "storage completion fits an event");
REP_STATIC_ASSERT(sizeof(rep_storage_service_v1_t) == 16 + 5 * sizeof(void *), "storage v1 table");

#ifdef __cplusplus
}
#endif
#endif
