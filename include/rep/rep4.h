/* REP ABI 4 foundation and the core service, major 1.
 *
 * NOT FROZEN. The contract is docs/device-services.md; this header follows it
 * and changes with it until the freeze conditions (§17) hold.
 *
 * Rules every ABI 4 header follows (device-services.md §4):
 * - data structs hold only fixed-width integers and char arrays, and have one
 *   layout on every target (ILP32 and LP64, including i386);
 * - 64-bit members sit at 8-byte offsets in structs whose size is a multiple
 *   of 8;
 * - native structs (service tables, the descriptor) hold pointers; their
 *   layout is asserted per data model;
 * - functions take and return only int32_t, uint32_t and pointers;
 * - nothing here depends on ESP-IDF, FreeRTOS, LVGL, the processor or the
 *   board. */
#ifndef REP_REP4_H
#define REP_REP4_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define REP_STATIC_ASSERT(condition, message) static_assert(condition, message)
extern "C" {
#else
#define REP_STATIC_ASSERT(condition, message) _Static_assert(condition, message)
#endif

#define REP4_ABI UINT32_C(4)

/* ---- status codes: one space for every service --------------------------
 * Non-negative values are success (some calls return a count). A negative
 * value this header does not know must be treated as a generic failure. */
#define REP_OK INT32_C(0)
#define REP_ERR_INVALID INT32_C(-1)     /* bad argument, flag or reserved field */
#define REP_ERR_STALE INT32_C(-2)       /* closed, foreign or forged handle */
#define REP_ERR_UNSUPPORTED INT32_C(-3) /* contract, version or feature absent */
#define REP_ERR_UNAVAILABLE INT32_C(-4) /* present but not usable now; revoked handle */
#define REP_ERR_BUSY INT32_C(-5)        /* held by another owner, or queue full; retry later */
#define REP_ERR_LIMIT INT32_C(-6)       /* quota of this instance reached */
#define REP_ERR_STOPPING INT32_C(-7)    /* instance is stopping; not an application error */
#define REP_ERR_DENIED INT32_C(-8)      /* not declared, refused by the user, or disabled */
#define REP_ERR_NO_MEMORY INT32_C(-9)
#define REP_ERR_IO INT32_C(-10)
#define REP_ERR_CANCELLED INT32_C(-11)
#define REP_ERR_TIMEOUT INT32_C(-12)

typedef uint32_t rep_handle_t; /* opaque; 0 is never a valid handle */

/* ---- service identifiers: permanent, never reused (§0.2, §12) ---------- */
#define REP_SVC_CORE UINT32_C(0x01)
#define REP_SVC_UI UINT32_C(0x02)
#define REP_SVC_DISPLAY UINT32_C(0x03)
#define REP_SVC_INPUT UINT32_C(0x04)
#define REP_SVC_DRAW UINT32_C(0x05)
#define REP_SVC_AUDIO_OUT UINT32_C(0x06)
#define REP_SVC_AUDIO_IN UINT32_C(0x07)
#define REP_SVC_MOTION UINT32_C(0x08)
#define REP_SVC_POWER UINT32_C(0x09)
#define REP_SVC_TIME UINT32_C(0x0A)
#define REP_SVC_DEADLINE UINT32_C(0x0B)
#define REP_SVC_STORAGE UINT32_C(0x0C)
#define REP_SVC_SETTINGS UINT32_C(0x0D)
#define REP_SVC_RANDOM UINT32_C(0x0E)
#define REP_SVC_NETWORK UINT32_C(0x0F)
#define REP_SVC_HTTP UINT32_C(0x10)
#define REP_SVC_MEDIA UINT32_C(0x11)

/* Presence of a service on this device (rep_service_info_t.state). */
#define REP_SVC_ABSENT UINT16_C(0)
#define REP_SVC_PRESENT UINT16_C(1)
#define REP_SVC_UNAVAILABLE UINT16_C(2)

/* Permission of this application for a service (rep_service_info_t.permission). */
#define REP_PERM_NOT_REQUIRED UINT16_C(0)
#define REP_PERM_GRANTED UINT16_C(1)
#define REP_PERM_NOT_DECLARED UINT16_C(2)
#define REP_PERM_DENIED_BY_USER UINT16_C(3)
#define REP_PERM_DISABLED_GLOBALLY UINT16_C(4)

/* Permission bits of the manifest (§7.2). */
#define REP_PERMISSION_MIC UINT32_C(0x1)
#define REP_PERMISSION_NETWORK UINT32_C(0x2)
#define REP_PERMISSION_REMOVABLE_STORAGE UINT32_C(0x4)
#define REP_PERMISSION_KNOWN UINT32_C(0x7)

/* Sample rates of the audio services (audio_out and audio_in `rates`). */
#define REP_AUDIO_RATE_8000 UINT32_C(0x01)
#define REP_AUDIO_RATE_16000 UINT32_C(0x02)
#define REP_AUDIO_RATE_24000 UINT32_C(0x04)
#define REP_AUDIO_RATE_32000 UINT32_C(0x08)
#define REP_AUDIO_RATE_48000 UINT32_C(0x10)

/* Feature word 0, bit 31, in every service: the reported major is deprecated. */
#define REP_SVC_F_DEPRECATED UINT32_C(0x80000000)

/* ---- data structs: one layout on every target ------------------------- */

/* Every request, result and info struct starts with struct_size (§4.3):
 * input: the caller's compiled size; bytes beyond what firmware knows must be
 * zero. Output: the caller's buffer size on entry; on return the number of
 * bytes firmware wrote, the rest of the caller's struct zeroed. */
typedef struct {
    uint32_t struct_size;
    uint32_t service;
    uint16_t state;        /* REP_SVC_ABSENT, _PRESENT, _UNAVAILABLE */
    uint16_t reason;       /* service-specific reason when UNAVAILABLE */
    uint16_t major_min;    /* oldest supported major; 0 when not implemented */
    uint16_t major_max;    /* newest supported major; 0 when not implemented */
    uint16_t minor_of_max; /* minor revision of major_max */
    uint16_t permission;   /* REP_PERM_* for this application */
    uint32_t features[2];  /* feature bits available now */
    uint32_t reserved;
} rep_service_info_t;

#define REP_EVENT_DATA_SIZE 24U
#define REP_EVENT_F_GUARANTEED UINT32_C(0x01) /* terminal notice or completion */
#define REP_EVENT_F_COALESCED UINT32_C(0x02)  /* replaced earlier undelivered updates */
#define REP_EVENT_F_DROPPED UINT32_C(0x04)    /* reserved: ABI 4 has no stream FIFO, never set */
#define REP_EVENT_F_GAP UINT32_C(0x08)        /* delivery was paused (suspend) */
#define REP_EVENT_F_TERMINAL UINT32_C(0x10)   /* last event for this handle */

/* Kinds 0x0001..0x00FF mean the same in every service; 0x0100.. per service.
 * A handle ends with exactly one COMPLETED (F_GUARANTEED | F_TERMINAL):
 * status is the final status; a session's or lease's payload carries a
 * uint16_t reason (expiry, revocation, ... are reasons, not kinds). Kinds 1,
 * 2, 3 and 5 are reserved and not produced (device-services §9.1). */
#define REP_EVENT_SERVICE_STATE UINT16_C(0x0001) /* reserved */
#define REP_EVENT_AVAILABLE UINT16_C(0x0002)     /* reserved */
#define REP_EVENT_REVOKED UINT16_C(0x0003)       /* reserved */
#define REP_EVENT_COMPLETED UINT16_C(0x0004)
#define REP_EVENT_EXPIRED UINT16_C(0x0005)       /* reserved */

/* Fixed at 64 bytes for the whole ABI 4 generation (§4.3 rule 6, §9.1). */
typedef struct {
    uint16_t service;
    uint16_t kind;
    uint32_t flags;          /* REP_EVENT_F_* */
    rep_handle_t handle;     /* 0 when the event concerns no handle */
    uint32_t revision;       /* source revision, increases per change */
    uint32_t correlation;    /* operation or gesture id, 0 if none */
    uint32_t payload_length; /* 0..REP_EVENT_DATA_SIZE */
    uint64_t monotonic_us;   /* when the reported state held */
    int32_t status;          /* final status or reason */
    uint32_t dropped;        /* reserved, 0 (no stream FIFO) */
    uint8_t data[REP_EVENT_DATA_SIZE];
} rep_event_v4_t;

/* Runtime limits of this device and firmware; measured, never hard-code them. */
typedef struct {
    uint32_t struct_size;
    uint32_t event_queue_capacity; /* 0: no stream FIFO; events are records */
    uint32_t max_operations;       /* terminal and state records per instance */
    uint32_t max_handles;          /* open handles per instance, all services */
    uint32_t callback_budget_us;
    uint32_t timer_min_period_us;
    uint32_t timer_quota;
    uint32_t heap_quota_bytes;
    uint32_t alloc_alignment;      /* minimum alignment of core alloc() */
    uint32_t frame_quota_bytes;    /* draw frames (PSRAM), apart from heap_quota_bytes */
    uint32_t reserved[2];
} rep_limits_t;

#define REP_SYS_F_24H UINT32_C(0x1)
#define REP_SYS_F_METRIC UINT32_C(0x2)

typedef struct {
    uint32_t struct_size;
    uint32_t abi;              /* REP4_ABI */
    uint32_t flags;            /* REP_SYS_F_* */
    uint32_t reserved;
    char firmware_version[32]; /* UTF-8, NUL-terminated */
    char locale[16];           /* BCP 47, NUL-terminated */
} rep_system_info_t;

/* State of a handle as handle_status() reports it. */
#define REP_HANDLE_OPEN UINT16_C(1)
#define REP_HANDLE_REVOKED UINT16_C(2)
#define REP_HANDLE_EXPIRED UINT16_C(3)
#define REP_HANDLE_CLOSED UINT16_C(4)

typedef struct {
    uint32_t struct_size;
    uint16_t service;     /* owning service */
    uint16_t state;       /* REP_HANDLE_* */
    int32_t final_status; /* reason when REVOKED, EXPIRED or CLOSED by the system */
    uint32_t reserved;
} rep_handle_status_t;

typedef struct {
    uint32_t abi;         /* REP4_ABI */
    uint32_t struct_size;
    uint32_t instance;    /* pass to every service function */
    uint32_t reserved;
} rep_context_v4_t;

/* ---- manifest: the ELF's .rep.abi section (§3.5) ----------------------- */

#define REP4_MANIFEST_MAGIC UINT32_C(0x31504552) /* "REP1", shared with ABI 1-3 */
#define REP4_MANIFEST_MAX_SERVICES 32U
#define REP4_DECL_REQUIRED UINT16_C(0x1) /* launch fails without it; else optional use */

/* One service the application uses, for every major from major_min to
 * major_max that it supports (1 <= major_min <= major_max). min_minor and
 * features state what it needs from major_min; each newer major in the range
 * is supported from its minor 0 and with no required feature bit, since a new
 * major restates the whole contract (device-services §3.6). service_get
 * accepts any major in the range; a REQUIRED declaration launches when the
 * firmware offers at least one major of the range on those terms. */
typedef struct {
    uint16_t service;
    uint8_t major_min;
    uint8_t major_max;
    uint16_t min_minor;   /* of major_min */
    uint16_t flags;       /* REP4_DECL_* */
    uint32_t features[2]; /* required feature bits of major_min (REQUIRED only) */
} rep4_service_decl_t;

typedef struct {
    uint32_t magic;       /* REP4_MANIFEST_MAGIC */
    uint32_t abi;         /* REP4_ABI */
    uint32_t struct_size; /* header and every declaration, in bytes */
    uint32_t permissions; /* REP_PERMISSION_* */
    uint32_t count;       /* declarations that follow, 1..32, sorted by service */
    uint32_t reserved[3];
} rep4_manifest_header_t;

/* ---- native structs: pointers; layout per data model ------------------- */

typedef struct {
    uint32_t service;
    uint16_t major;
    uint16_t minor;
    uint32_t struct_size; /* bytes of the whole table */
    uint32_t reserved;
} rep_table_header_t;

/* True when the table has `member`, i.e. firmware implements that minor. */
#define REP_HAS(table, member) \
    (offsetof(__typeof__(*(table)), member) + sizeof((table)->member) <= (table)->header.struct_size)
#define REP_HAS_T(type, table, member) \
    (offsetof(type, member) + sizeof(((type *)0)->member) <= (table)->header.struct_size)

#define REP_LOG_ERROR UINT32_C(0)
#define REP_LOG_WARNING UINT32_C(1)
#define REP_LOG_INFO UINT32_C(2)
#define REP_LOG_DEBUG UINT32_C(3)
#define REP_LOG_MAX_BYTES 160U

#define REP_TIMER_F_ONE_SHOT UINT32_C(0x1)
#define REP_CORE_EVENT_TIMER UINT16_C(0x0100)

/* Payload of REP_CORE_EVENT_TIMER (payload_length 8). */
typedef struct {
    uint32_t expirations; /* > 1 when ticks were coalesced */
    uint32_t reserved;
} rep_core_timer_event_t;


/* Core service, major 1. Every function runs only on the executor inside a
 * callback of `instance` (§13); otherwise it returns REP_ERR_INVALID.
 * Pointer arguments are borrowed for the call (§10.1): they may point into the
 * loaded image, an alloc() block or the calling callback's stack, and the
 * system never keeps them after the call returns. */
typedef struct rep_core_v1 {
    rep_table_header_t header; /* REP_SVC_CORE, major 1 */
    int32_t (*service_info)(uint32_t instance, uint32_t service, rep_service_info_t *out);
    int32_t (*service_get)(uint32_t instance, uint32_t service, uint32_t major,
                           uint32_t min_minor, const void **out_table);
    int32_t (*limits)(uint32_t instance, rep_limits_t *out);
    int32_t (*system_info)(uint32_t instance, rep_system_info_t *out);
    /* Queues the line (at most REP_LOG_MAX_BYTES) and returns; the system
     * writes it later. A full queue drops it; the drop is reported. */
    int32_t (*log)(uint32_t instance, uint32_t level, const char *text, uint32_t length);
    int32_t (*monotonic_us)(uint32_t instance, uint64_t *out);
    int32_t (*alloc)(uint32_t instance, uint32_t bytes, void **out);
    int32_t (*release)(uint32_t instance, void *pointer);
    int32_t (*timer_start)(uint32_t instance, uint32_t period_us, uint32_t flags,
                           rep_handle_t *out);
    int32_t (*handle_close)(uint32_t instance, rep_handle_t handle);
    int32_t (*handle_status)(uint32_t instance, rep_handle_t handle, rep_handle_status_t *out);
    /* Re-arms, changes or disarms (period_us 0) a timer in place; the handle
     * stays the same and undelivered expirations are discarded. */
    int32_t (*timer_set)(uint32_t instance, rep_handle_t timer, uint32_t period_us, uint32_t flags);
} rep_core_v1_t;

typedef int32_t (*rep_callback_v4_t)(const rep_context_v4_t *context);
/* start and on_event are required. init, suspend, resume, stop and destroy
 * may be NULL: the system then skips that step as if it returned 0
 * (device-services §8.3). */
typedef struct {
    uint32_t abi;         /* REP4_ABI */
    uint32_t struct_size; /* sizeof(rep_descriptor_v4_t) */
    rep_callback_v4_t init;
    rep_callback_v4_t start;
    int32_t (*on_event)(const rep_context_v4_t *context, const rep_event_v4_t *event);
    rep_callback_v4_t suspend;
    rep_callback_v4_t resume;
    rep_callback_v4_t stop;
    rep_callback_v4_t destroy;
} rep_descriptor_v4_t;

/* The one symbol an ABI 4 ELF defines for the loader. The ELF must have no
 * unresolved symbol; libraries it needs are linked into it (§3.2). Declared
 * with default visibility, so the definition is exported from C and C++
 * built with -fvisibility=hidden (sdk/cmake/Rep4App.cmake). */
__attribute__((visibility("default")))
const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *core);

/* Declares the manifest. The name must be rep4_manifest: the SDK build
 * (sdk/cmake/Rep4App.cmake) keeps that symbol, and with any other name the
 * linker drops .rep.abi and the loader refuses the ELF. The first declaration
 * must be core:
 *   REP4_MANIFEST(rep4_manifest, 0,
 *                 REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
 *                 REP4_USE(REP_SVC_AUDIO_OUT, 1, 0));
 * Usable once per application, at file scope, from C (C11 and later) and C++
 * (C++17 and later); both produce the same .rep.abi bytes. It also defines
 * the type name##_rep4_t and the unused constant name##_rep4_decls. */
#ifdef __cplusplus
#define REP4_MANIFEST_LINKAGE extern "C"
#else
#define REP4_MANIFEST_LINKAGE
#endif
#define REP4_REQUIRE_RANGE(service, major_min, major_max, min_minor, features0, features1) \
    {(uint16_t)(service), (uint8_t)(major_min), (uint8_t)(major_max), (uint16_t)(min_minor), \
     REP4_DECL_REQUIRED, {(uint32_t)(features0), (uint32_t)(features1)}}
#define REP4_USE_RANGE(service, major_min, major_max, min_minor) \
    {(uint16_t)(service), (uint8_t)(major_min), (uint8_t)(major_max), (uint16_t)(min_minor), 0, {0, 0}}
#define REP4_REQUIRE(service, major, min_minor, features0, features1) \
    REP4_REQUIRE_RANGE(service, major, major, min_minor, features0, features1)
#define REP4_USE(service, major, min_minor) REP4_USE_RANGE(service, major, major, min_minor)
#define REP4_MANIFEST(name, permission_bits, ...) \
    static const rep4_service_decl_t name##_rep4_decls[] __attribute__((unused)) = {__VA_ARGS__}; \
    typedef struct { \
        rep4_manifest_header_t header; \
        rep4_service_decl_t services[sizeof(name##_rep4_decls) / sizeof(rep4_service_decl_t)]; \
    } name##_rep4_t; \
    REP4_MANIFEST_LINKAGE __attribute__((used, section(".rep.abi"), aligned(4))) \
    const name##_rep4_t name = { \
        {REP4_MANIFEST_MAGIC, REP4_ABI, (uint32_t)sizeof(name##_rep4_t), (uint32_t)(permission_bits), \
         (uint32_t)(sizeof(name##_rep4_decls) / sizeof(rep4_service_decl_t)), {0, 0, 0}}, \
        {__VA_ARGS__}}

/* ---- layout assertions ---------------------------------------------------- */
REP_STATIC_ASSERT(sizeof(rep_service_info_t) == 32, "service info");
REP_STATIC_ASSERT(offsetof(rep_service_info_t, features) == 20, "service info features");
REP_STATIC_ASSERT(sizeof(rep_event_v4_t) == 64, "event");
REP_STATIC_ASSERT(offsetof(rep_event_v4_t, monotonic_us) == 24, "event time");
REP_STATIC_ASSERT(offsetof(rep_event_v4_t, data) == 40, "event data");
REP_STATIC_ASSERT(sizeof(rep_limits_t) == 48, "limits");
REP_STATIC_ASSERT(sizeof(rep_system_info_t) == 64, "system info");
REP_STATIC_ASSERT(sizeof(rep_handle_status_t) == 16, "handle status");
REP_STATIC_ASSERT(sizeof(rep_context_v4_t) == 16, "context");
REP_STATIC_ASSERT(sizeof(rep4_service_decl_t) == 16, "service declaration");
REP_STATIC_ASSERT(offsetof(rep4_service_decl_t, major_max) == 3, "service declaration majors");
REP_STATIC_ASSERT(sizeof(rep4_manifest_header_t) == 32, "manifest header");
REP_STATIC_ASSERT(sizeof(rep_core_timer_event_t) == 8, "timer payload");
REP_STATIC_ASSERT(sizeof(rep_table_header_t) == 16, "table header");
REP_STATIC_ASSERT(sizeof(rep_core_v1_t) == 16 + 12 * sizeof(void *), "core v1 table");
REP_STATIC_ASSERT(sizeof(rep_descriptor_v4_t) == 8 + 7 * sizeof(void *), "descriptor v4");

#ifdef __cplusplus
}
#endif
#endif
