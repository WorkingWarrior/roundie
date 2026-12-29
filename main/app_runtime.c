#include "app_runtime.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_APP_RUNTIME
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "roundie_boot_guard.h"
#include "roundie_elf.h"
#include "roundie_elf_deadline.h"
#include "roundie_ota.h"
#include "esp_log.h"
#include "rep/rep_storage_v1.h"
#include "roundie_packages.h"
#include "roundie_bounded_io.h"
#include "roundie_storage_mode.h"
#include "roundie_watchface.h"
#include "storage_diagnostics.h"
#include "roundie_storage_io.h"
#if CONFIG_ROUNDIE_DEV_ELF
#include "elf_diagnostics.h"
#endif

_Static_assert(ROUNDIE_BOOT_APP_ID == ROUNDIE_PACKAGE_ID, "BootGuard stores a whole package ID");

/* Package whose application storage the loaded or last instance holds. */
static char storage_owner[ROUNDIE_PACKAGE_ID];
static uint8_t storage_buffer[REP_STORAGE_CAPACITY];

static bool staging_busy(void)
{
#if CONFIG_ROUNDIE_DEV_ELF
    return roundie_elf_transfer_busy();
#else
    return false;
#endif
}

/* Everything that lets an application or a package transaction run, except the mode. */
static bool admission_conditions(void)
{
    roundie_boot_status_t boot;
    roundie_boot_status(&boot);
    roundie_ota_status_t ota;
    roundie_ota_status(&ota);
    return !boot.safe && boot.stage == ROUNDIE_BOOT_STABLE &&
        ota.initialized && ota.boot_checked && ota.boot_passed &&
        ota.running.state == ESP_OTA_IMG_VALID && ota.phase == ROUNDIE_OTA_IDLE &&
        strcmp(ota.running.label, ota.boot) == 0 && roundie_storage_available() &&
        !roundie_storage_claim_ota_active();
}

/* No application starts in USB storage mode; packages are still installed there. */
bool roundie_app_runtime_allowed(void)
{
    return !roundie_storage_mode_active() && admission_conditions();
}

/* A package transaction would be admitted now. True in USB storage mode once the boot is stable. */
bool roundie_app_runtime_packages_ready(void)
{
    return admission_conditions() && !roundie_elf_busy() && !staging_busy() && !roundie_packages_busy();
}

/* Detached storage writes count (docs/device-services.md section 8.3): a
 * planned restart, OTA, USB storage mode or sleep waits until every accepted
 * write is on Flash. Launches do not wait: the storage queue is FIFO across
 * instances, so the next instance's jobs run after them. */
bool roundie_app_runtime_busy(void)
{
    return staging_busy() || roundie_elf_busy() || roundie_packages_busy() || roundie_elf_storage4_pending() != 0;
}

const char *roundie_app_runtime_busy_reason(void)
{
    if (roundie_elf_busy()) {
        return "app";
    }
    if (roundie_elf_storage4_pending() != 0) {
        return "storage";
    }
    if (staging_busy()) {
        return "transfer";
    }
    if (roundie_packages_busy()) {
        return "package";
    }
    return NULL;
}

bool roundie_app_runtime_upload_busy(void)
{
    return staging_busy() || roundie_packages_busy();
}

bool roundie_app_runtime_admit(void)
{
    bool permitted = roundie_app_runtime_allowed() && !roundie_packages_busy();
    roundie_elf_set_allowed(permitted);
    return permitted;
}

static void reconcile(int64_t now_us)
{
#if CONFIG_ROUNDIE_DEV_ELF
    roundie_elf_poll(now_us);
#else
    (void)now_us;
    roundie_app_runtime_admit();
#endif
}

/* Flash write of the blob an unloaded instance wrote. While a package
 * transaction, an upload or a policy change blocks it, the blob stays pending;
 * no package launch is admitted until it is saved. */
static void persist_storage(void)
{
    size_t length;
    if (storage_owner[0] == '\0' || !roundie_app_runtime_allowed() || staging_busy() || roundie_elf_busy() ||
        roundie_packages_busy() ||
        !roundie_elf_storage_take(storage_buffer, &length)) {
        return;
    }
    esp_err_t error = roundie_packages_data_write(storage_owner, storage_buffer, length);
    if (error != ESP_OK) {
        roundie_packages_status_t packages;
        roundie_packages_status(&packages);
        ESP_LOGW("app_storage", "%s: %zu bytes not saved: error %d (%s)", storage_owner, length,
                 (int)error, packages.error);
    }
    storage_owner[0] = '\0';
}

void roundie_app_runtime_poll(int64_t now_us)
{
    reconcile(now_us);
    roundie_packages_poll(now_us);
    roundie_watchface_poll(now_us);
    if (!roundie_elf_busy()) {
        roundie_boot_app_loaded("", NULL);
        persist_storage();
    }
}

bool roundie_packages_allowed(void)
{
    return admission_conditions();
}

bool roundie_packages_blocked(const char *id, const uint8_t elf_digest[32])
{
    return roundie_boot_app_blocked(id, elf_digest);
}

bool roundie_packages_unblock(const char *id)
{
    return roundie_boot_app_unblock(id);
}

bool roundie_packages_runtime_busy(void)
{
    return roundie_elf_busy() || staging_busy();
}

bool roundie_packages_capacity(size_t *free_bytes)
{
    size_t total;
    size_t used;
    if (!roundie_storage_usage(&total, &used)) {
        return false;
    }
    *free_bytes = total - used;
    return true;
}

int64_t roundie_packages_clock(void)
{
    return esp_timer_get_time();
}

void *roundie_packages_allocate(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void roundie_packages_free(void *memory)
{
    heap_caps_free(memory);
}

/* The watch face store shares the package store's admission, capacity and
 * PSRAM buffers (docs/watch-face-platform.md). */
static const roundie_watchface_store_platform_t face_store = {
    roundie_packages_allowed, roundie_packages_capacity, roundie_packages_allocate, roundie_packages_free,
    roundie_packages_clock,
};

void roundie_app_runtime_faces_init(bool fallback_only)
{
    roundie_watchface_init(&face_store, fallback_only);
}

/* An application moved from ABI 3 to ABI 4 keeps its data: the ABI 3 blob is
 * copied once into its private files as "abi3.bin", where it reads it. The
 * blob itself stays. */
static void adopt_abi3_data(const char *id, const char *directory)
{
    size_t length = 0;
    if (roundie_packages_data_read(id, storage_buffer, sizeof(storage_buffer), &length) != ESP_OK || length == 0) {
        return;
    }
    char path[sizeof(ROUNDIE_APP_DATA_DIRECTORY) + ROUNDIE_PACKAGE_ID + 10];
    snprintf(path, sizeof(path), "%s/abi3.bin", directory);
    if ((roundie_io_mkdir(ROUNDIE_APP_DATA_DIRECTORY, 0700) != 0 && errno != EEXIST) ||
        (roundie_io_mkdir(directory, 0700) != 0 && errno != EEXIST)) {
        ESP_LOGW("app_storage", "%s: old data not adopted (directory, errno %d)", id, errno);
        return;
    }
    int file = roundie_io_open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (file < 0) {
        return; /* adopted before */
    }
    bool written = roundie_io_write_exact(file, storage_buffer, length);
    if (roundie_io_close(file) != 0 || !written) {
        ESP_LOGW("app_storage", "%s: old data not adopted (write)", id);
        (void)roundie_io_unlink(path);
    }
}

int roundie_packages_execute(const char *id, uint8_t *bytes, size_t size, uint16_t abi,
                             const uint8_t elf_digest[32])
{
    /* Reopen admission after a package transaction has retired. Runtime still
     * checks its own policy/reservation before accepting the input. */
    reconcile(esp_timer_get_time());
    persist_storage(); /* the previous instance's blob, before reading this one */
    if (abi == 3) {
        size_t length = 0;
        esp_err_t read = roundie_packages_data_read(id, storage_buffer, sizeof(storage_buffer), &length);
        if (read != ESP_OK) {
            ESP_LOGW("app_storage", "%s: stored data unreadable (error %d); starting empty", id, (int)read);
        }
        if (!roundie_elf_storage_set(storage_buffer, length)) {
            return ESP_ERR_INVALID_STATE; /* an earlier blob is still unsaved */
        }
        memcpy(storage_owner, id, strlen(id) + 1);
    }
    /* ABI 4 private files (section 12.12); other ABIs get none. */
    char directory[sizeof(ROUNDIE_APP_DATA_DIRECTORY) + ROUNDIE_PACKAGE_ID + 1];
    snprintf(directory, sizeof(directory), "%s/%s", ROUNDIE_APP_DATA_DIRECTORY, id);
    if (abi == 4) {
        adopt_abi3_data(id, directory);
    }
    roundie_elf_storage4_bind(abi == 4 ? directory : NULL);
    roundie_elf_deadline4_bind(abi == 4 ? id : NULL, elf_digest);
    roundie_boot_app_loaded(id, elf_digest);
    esp_err_t error = abi == 1 ? roundie_elf_submit(bytes, size) : roundie_elf_start(bytes, size);
    if (error != ESP_OK) {
        roundie_elf_storage_clear();
        roundie_boot_app_loaded("", NULL);
    }
    return error;
}
#endif
