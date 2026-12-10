/* ABI 4 storage service v1 (docs/device-services.md section 12.12).
 *
 * Executor side: the table functions validate and copy their inputs into a
 * job, then submit an operation (section 8.2). Worker side:
 * roundie_elf_storage4_poll(), called by the one owner of /storage
 * (io_worker on the board), runs at most one job per call with bounded VFS
 * calls (roundie_io_*, at most ROUNDIE_IO_CHUNK bytes each). Nothing the
 * worker touches is application memory, so operations never hold an
 * instance (section 8.4).
 *
 * Ownership of a job's data: a write's copy belongs to the job until the
 * worker has used it; a read's result belongs to the job from the worker's
 * successful finish until the release hook (the handle was closed or the
 * instance stopped). A job that did not finish with REP_OK is freed by the
 * worker at once. Only the executor frees a DONE job, so result() copies out
 * of it without holding the lock.
 *
 * Detached jobs (section 8.3): a write or remove whose handle is gone (closed,
 * the instance stopped, or submitted in on_stop/on_destroy, with no handle at
 * all) still runs, from its own copies, unless the application cancelled it
 * first; its result goes to the log only. A detached read is skipped: nobody
 * can read its data. */
#include <errno.h>
#include <inttypes.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "manager_private.h"
#include "roundie_bounded_io.h"
#include "roundie_platform.h"
#include "rep/rep4_storage.h"

#define STORAGE4_DIRECTORY_MAX 96U
#define STORAGE4_PATH_MAX (STORAGE4_DIRECTORY_MAX + REP_STORAGE_NAME_MAX + 4U)

typedef enum {
    JOB_FREE,
    JOB_RESERVED, /* executor filling it in */
    JOB_QUEUED,
    JOB_RUNNING,  /* worker owns it */
    JOB_DONE,     /* finished REP_OK; freed by the release hook */
} job_state_t;

typedef enum {
    JOB_READ = 1,
    JOB_WRITE,
    JOB_REMOVE,
} job_kind_t;

typedef struct {
    uint8_t state;
    uint8_t kind;
    uint32_t token;
    uint32_t serial;       /* FIFO order of submission */
    uint32_t offset;
    uint32_t length;       /* requested (read) or supplied (write) bytes */
    uint32_t result_length;
    uint8_t *data;         /* write input or read result */
    char directory[STORAGE4_DIRECTORY_MAX];
    char name[REP_STORAGE_NAME_MAX];
    int64_t queued_us;     /* submission time (timing measurement only) */
} job_t;

static roundie_lock_t lock = ROUNDIE_LOCK_INITIALIZER;
static job_t jobs[ROUNDIE_ELF_STORAGE4_JOBS];
static uint32_t serial;
/* The slowest job since the last roundie_elf_storage4_slowest() call; worker
 * only. Measurement of the operation latency the application sees. */
static roundie_elf_storage4_timing_t slowest;
static int64_t scan_us; /* usage() time of the job being run */
static uint32_t scan_files;
static char bound[STORAGE4_DIRECTORY_MAX]; /* "" while no application has storage */

void roundie_elf_storage4_bind(const char *directory)
{
    char copy[STORAGE4_DIRECTORY_MAX] = "";
    if (directory != NULL && strlen(directory) < sizeof(copy)) {
        memcpy(copy, directory, strlen(directory) + 1);
    }
    roundie_lock(&lock);
    memcpy(bound, copy, sizeof(bound));
    roundie_unlock(&lock);
}

/* [A-Za-z0-9._-], 1..REP_STORAGE_NAME_MAX-1 bytes, not starting with '.'.
 * Every byte is checked to be application memory before it is read. */
static bool name_copy(uint32_t instance, const char *name, char *out)
{
    for (uint32_t i = 0; i < REP_STORAGE_NAME_MAX; i++) {
        if (!roundie_elf_app_range(instance, name + i, 1, false)) {
            return false;
        }
        char c = name[i];
        if (c == '\0') {
            out[i] = '\0';
            return i != 0;
        }
        bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || (c == '.' && i != 0);
        if (!allowed) {
            return false;
        }
        out[i] = c;
    }
    return false; /* no NUL within REP_STORAGE_NAME_MAX bytes */
}

static int32_t submit(uint32_t instance, job_kind_t kind, const char *name, uint32_t offset, const void *data,
                      uint32_t length, rep_handle_t *out_operation)
{
    if (!roundie_elf_app_range(instance, out_operation, sizeof(*out_operation), true) ||
        ((uintptr_t)out_operation & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out_operation = 0;
    char copied_name[REP_STORAGE_NAME_MAX];
    if (!name_copy(instance, name, copied_name)) {
        return REP_ERR_INVALID;
    }
    if (length > REP_STORAGE_IO_MAX || (kind == JOB_READ && length == 0)) {
        return REP_ERR_INVALID;
    }
    if (kind == JOB_WRITE && length != 0 && !roundie_elf_app_range(instance, data, length, false)) {
        return REP_ERR_INVALID;
    }
    uint8_t *copy = NULL;
    if (kind == JOB_WRITE && length != 0) {
        copy = malloc(length);
        if (copy == NULL) {
            return REP_ERR_NO_MEMORY;
        }
        memcpy(copy, data, length);
    }
    job_t *job = NULL;
    int32_t result = REP_ERR_BUSY;
    roundie_lock(&lock);
    if (bound[0] == '\0') {
        result = REP_ERR_UNAVAILABLE;
    } else {
        for (uint32_t i = 0; i < ROUNDIE_ELF_STORAGE4_JOBS; i++) {
            if (jobs[i].state == JOB_FREE) {
                job = &jobs[i];
                job->state = JOB_RESERVED;
                memcpy(job->directory, bound, sizeof(job->directory));
                break;
            }
        }
    }
    roundie_unlock(&lock);
    if (job == NULL) {
        free(copy);
        return result;
    }
    uint32_t handle = 0;
    uint32_t token = 0;
    result = roundie_elf_op_submit(instance, REP_SVC_STORAGE, &handle, &token);
    if (result == REP_ERR_STOPPING && kind != JOB_READ) {
        /* on_stop or on_destroy: accepted with no handle (section 8.3). */
        result = roundie_elf_op_submit_detached(instance, REP_SVC_STORAGE, &token);
    }
    roundie_lock(&lock);
    if (result == REP_OK) {
        job->kind = (uint8_t)kind;
        job->token = token;
        job->serial = ++serial;
        job->queued_us = roundie_time_us();
        job->offset = offset;
        job->length = length;
        job->result_length = 0;
        job->data = copy;
        memcpy(job->name, copied_name, sizeof(job->name));
        job->state = JOB_QUEUED;
    } else {
        job->state = JOB_FREE;
    }
    roundie_unlock(&lock);
    if (result != REP_OK) {
        free(copy);
        return result;
    }
    roundie_elf_worker_wake(); /* io_worker runs the job (E5b) */
    *out_operation = handle;
    return REP_OK;
}

static int32_t storage_read(uint32_t instance, const char *name, uint32_t offset, uint32_t length,
                            rep_handle_t *out_operation)
{
    return submit(instance, JOB_READ, name, offset, NULL, length, out_operation);
}

static int32_t storage_write(uint32_t instance, const char *name, const void *data, uint32_t length,
                             rep_handle_t *out_operation)
{
    return submit(instance, JOB_WRITE, name, 0, data, length, out_operation);
}

static int32_t storage_remove(uint32_t instance, const char *name, rep_handle_t *out_operation)
{
    return submit(instance, JOB_REMOVE, name, 0, NULL, 0, out_operation);
}

static int32_t storage_cancel(uint32_t instance, rep_handle_t operation)
{
    return roundie_elf_op_cancel(instance, REP_SVC_STORAGE, operation);
}

static int32_t storage_result(uint32_t instance, rep_handle_t operation, uint32_t offset, void *buffer,
                              uint32_t capacity, uint32_t *out_length)
{
    if (!roundie_elf_app_range(instance, out_length, sizeof(*out_length), true) ||
        ((uintptr_t)out_length & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out_length = 0;
    if (capacity != 0 && !roundie_elf_app_range(instance, buffer, capacity, true)) {
        return REP_ERR_INVALID;
    }
    uint32_t token = 0;
    bool finished = false;
    int32_t result = roundie_elf_op_find(instance, REP_SVC_STORAGE, operation, &token, &finished);
    if (result != REP_OK) {
        return result;
    }
    if (!finished) {
        return REP_ERR_BUSY;
    }
    job_t *job = NULL;
    roundie_lock(&lock);
    for (uint32_t i = 0; i < ROUNDIE_ELF_STORAGE4_JOBS; i++) {
        if (jobs[i].state == JOB_DONE && jobs[i].token == token) {
            job = &jobs[i];
        }
    }
    roundie_unlock(&lock);
    /* No data: a write or remove, or a read that did not succeed. */
    if (job == NULL || job->kind != JOB_READ) {
        return REP_ERR_INVALID;
    }
    /* A DONE job is freed only by released(), on this task: safe unlocked. */
    if (offset > job->result_length) {
        return REP_ERR_INVALID;
    }
    uint32_t copied = job->result_length - offset;
    if (copied > capacity) {
        copied = capacity;
    }
    if (copied != 0) {
        memcpy(buffer, job->data + offset, copied);
    }
    *out_length = copied;
    return REP_OK;
}

const rep_storage_service_v1_t roundie_elf_storage4_table = {
    {REP_SVC_STORAGE, 1, 0, sizeof(rep_storage_service_v1_t), 0},
    storage_read,
    storage_write,
    storage_remove,
    storage_cancel,
    storage_result,
};

/* Executor, outside the runtime lock: the operation's handle is gone. */
void roundie_elf_storage4_released(uint32_t token)
{
    uint8_t *data = NULL;
    roundie_lock(&lock);
    for (uint32_t i = 0; i < ROUNDIE_ELF_STORAGE4_JOBS; i++) {
        if (jobs[i].state == JOB_DONE && jobs[i].token == token) {
            data = jobs[i].data;
            memset(&jobs[i], 0, sizeof(jobs[i]));
        }
    }
    roundie_unlock(&lock);
    free(data);
}

/* ---- worker side: /storage VFS calls through roundie_io_* ---- */

static bool path_join(char *out, size_t capacity, const char *directory, const char *prefix, const char *name)
{
    int written = snprintf(out, capacity, "%s/%s%s", directory, prefix, name);
    return written > 0 && (size_t)written < capacity;
}

/* Creates the directory and its parent; existing ones are fine. */
static bool directory_ready(const char *directory)
{
    char parent[STORAGE4_DIRECTORY_MAX];
    memcpy(parent, directory, sizeof(parent));
    char *slash = strrchr(parent, '/');
    if (slash != NULL && slash != parent) {
        *slash = '\0';
        if (roundie_io_mkdir(parent, 0700) != 0 && errno != EEXIST) {
            return false;
        }
    }
    return roundie_io_mkdir(directory, 0700) == 0 || errno == EEXIST;
}

/* Bytes and files the application uses, not counting `except`. */
static bool usage(const char *directory, const char *except, uint64_t *bytes, uint32_t *files)
{
    *bytes = 0;
    *files = 0;
    DIR *listing = roundie_io_opendir(directory);
    if (listing == NULL) {
        return errno == ENOENT;
    }
    bool complete = true;
    struct dirent *entry;
    while ((entry = roundie_io_readdir(listing)) != NULL) {
        if (entry->d_name[0] == '.' || strcmp(entry->d_name, except) == 0) {
            continue; /* ".", "..", temporary files */
        }
        char path[STORAGE4_PATH_MAX];
        struct stat info;
        if (!path_join(path, sizeof(path), directory, "", entry->d_name) || roundie_io_stat(path, &info) != 0) {
            complete = false;
            break;
        }
        *bytes += (uint64_t)info.st_size;
        (*files)++;
    }
    roundie_io_closedir(listing);
    return complete;
}

static int32_t run_read(job_t *job, rep_storage_completion_t *completion)
{
    char path[STORAGE4_PATH_MAX];
    if (!path_join(path, sizeof(path), job->directory, "", job->name)) {
        return REP_ERR_IO;
    }
    int file = roundie_io_open(path, O_RDONLY, 0);
    if (file < 0) {
        return errno == ENOENT ? REP_ERR_UNAVAILABLE : REP_ERR_IO;
    }
    int32_t result = REP_OK;
    struct stat info;
    if (roundie_io_fstat(file, &info) != 0) {
        result = REP_ERR_IO;
    }
    uint32_t available = 0;
    if (result == REP_OK && (uint64_t)job->offset < (uint64_t)info.st_size) {
        uint64_t rest = (uint64_t)info.st_size - job->offset;
        available = rest < job->length ? (uint32_t)rest : job->length;
    }
    if (result == REP_OK) {
        job->data = malloc(job->length);
        if (job->data == NULL) {
            result = REP_ERR_NO_MEMORY;
        }
    }
    if (result == REP_OK && available != 0) {
        if (roundie_io_lseek(file, (off_t)job->offset, SEEK_SET) != (off_t)job->offset ||
            !roundie_io_read_exact(file, job->data, available)) {
            result = REP_ERR_IO;
        }
    }
    roundie_io_close(file);
    if (result == REP_OK) {
        job->result_length = available;
        completion->bytes = available;
        completion->file_size = (uint32_t)info.st_size;
    }
    return result;
}

static int32_t run_write(job_t *job, rep_storage_completion_t *completion)
{
    char path[STORAGE4_PATH_MAX];
    char temporary[STORAGE4_PATH_MAX];
    if (!path_join(path, sizeof(path), job->directory, "", job->name) ||
        !path_join(temporary, sizeof(temporary), job->directory, ".t.", job->name)) {
        return REP_ERR_IO;
    }
    uint64_t used = 0;
    uint32_t files = 0;
    int64_t scanned = roundie_time_us();
    bool counted = usage(job->directory, job->name, &used, &files);
    scan_us = roundie_time_us() - scanned;
    scan_files = files;
    if (!counted) {
        return REP_ERR_IO;
    }
    if (used + job->length > CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES ||
        files + 1U > CONFIG_ROUNDIE_REP4_STORAGE_FILES) {
        return REP_ERR_LIMIT;
    }
    if (!directory_ready(job->directory)) {
        return REP_ERR_IO;
    }
    if (roundie_elf_op_should_stop(job->token)) {
        return REP_ERR_CANCELLED; /* the last point before anything changes */
    }
    int file = roundie_io_open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (file < 0) {
        return REP_ERR_IO;
    }
    bool written = job->length == 0 || roundie_io_write_exact(file, job->data, job->length);
    written = roundie_io_fsync(file) == 0 && written;
    written = roundie_io_close(file) == 0 && written;
    /* rename() replaces the old file atomically (LittleFS and POSIX). */
    if (!written || roundie_io_rename(temporary, path) != 0) {
        roundie_io_unlink(temporary);
        return REP_ERR_IO;
    }
    completion->bytes = job->length;
    completion->file_size = job->length;
    return REP_OK;
}

static int32_t run_remove(job_t *job)
{
    char path[STORAGE4_PATH_MAX];
    if (!path_join(path, sizeof(path), job->directory, "", job->name)) {
        return REP_ERR_IO;
    }
    if (roundie_io_unlink(path) != 0) {
        return errno == ENOENT ? REP_ERR_UNAVAILABLE : REP_ERR_IO;
    }
    return REP_OK;
}

bool roundie_elf_storage4_poll(void)
{
    job_t *job = NULL;
    roundie_lock(&lock);
    for (uint32_t i = 0; i < ROUNDIE_ELF_STORAGE4_JOBS; i++) {
        if (jobs[i].state == JOB_QUEUED && (job == NULL || jobs[i].serial < job->serial)) {
            job = &jobs[i];
        }
    }
    if (job != NULL) {
        job->state = JOB_RUNNING;
    }
    roundie_unlock(&lock);
    if (job == NULL) {
        return false;
    }
    rep_storage_completion_t completion = {0, 0};
    int64_t started_us = roundie_time_us();
    scan_us = 0;
    scan_files = 0;
    bool detached = false;
    int32_t result = roundie_elf_op_begin(job->token, &detached);
    bool ran = result == REP_OK && !(detached && job->kind == JOB_READ);
    if (result == REP_OK && detached && job->kind == JOB_READ) {
        result = REP_ERR_STOPPING; /* nobody reads it */
    } else if (result == REP_OK) {
        if (job->kind == JOB_READ) {
            result = run_read(job, &completion);
        } else if (job->kind == JOB_WRITE) {
            result = run_write(job, &completion);
        } else {
            result = run_remove(job);
        }
    } else if (result != REP_ERR_CANCELLED) {
        result = REP_ERR_STOPPING; /* detached or stale: nobody reads it */
    }
    /* A successful read is DONE before op_finish publishes the completion:
     * from then on the executor may call result() or, after close or STOP,
     * released(token), and both look for a DONE job. */
    uint32_t token = job->token;
    bool keep = result == REP_OK && job->kind == JOB_READ;
    if (keep) {
        roundie_lock(&lock);
        job->state = JOB_DONE; /* its data waits for result() */
        roundie_unlock(&lock);
    }
    int64_t ended_us = roundie_time_us();
    if (ended_us - job->queued_us > slowest.total_us) {
        slowest.total_us = ended_us - job->queued_us;
        slowest.wait_us = started_us - job->queued_us;
        slowest.scan_us = scan_us;
        slowest.run_us = ended_us - started_us;
        slowest.files = scan_files;
        slowest.kind = job->kind;
    }
    int32_t finished = roundie_elf_op_finish(token, result, 0, &completion, sizeof(completion));
    /* Detached before it began or while it ran: the log is its only report. */
    if (ran && job->kind != JOB_READ && (detached || finished == REP_ERR_STOPPING)) {
        ESP_LOGI("storage4", "Detached %s %s/%s: %" PRId32, job->kind == JOB_WRITE ? "write" : "remove",
                 job->directory, job->name, result);
    }
    uint8_t *data = NULL;
    roundie_lock(&lock);
    /* Not published (detached or stale): nobody reads it or releases it. A
     * kept job still holding this token has not been released. */
    bool owned = !keep || (finished != REP_OK && job->state == JOB_DONE && job->token == token);
    if (owned) {
        data = job->data;
        memset(job, 0, sizeof(*job));
    }
    roundie_unlock(&lock);
    free(data);
    return true;
}

uint32_t roundie_elf_storage4_pending(void)
{
    uint32_t pending = 0;
    roundie_lock(&lock);
    for (uint32_t i = 0; i < ROUNDIE_ELF_STORAGE4_JOBS; i++) {
        if (jobs[i].state == JOB_RESERVED || jobs[i].state == JOB_QUEUED || jobs[i].state == JOB_RUNNING) {
            pending++;
        }
    }
    roundie_unlock(&lock);
    return pending;
}

void roundie_elf_storage4_slowest(roundie_elf_storage4_timing_t *out)
{
    *out = slowest;
    memset(&slowest, 0, sizeof(slowest));
}
