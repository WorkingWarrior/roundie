/* DRAFT, NOT A PUBLIC HEADER. Prototype of the ABI 4 foundation described in
 * docs/device-services.md, used only by the layout conformance test in this
 * directory. It is not installed, not exported by firmware and not frozen.
 *
 * Layout rules exercised here (device-services.md, "Binary layout"):
 * - data structs contain only fixed-width integers and char arrays, no
 *   pointers, enums, bool, float or size-dependent types; their layout must
 *   be identical on every target, including LP64 hosts and i386;
 * - 64-bit members sit at 8-byte-aligned offsets and such structs have a size
 *   that is a multiple of 8, so i386 (4-byte uint64_t alignment) agrees;
 * - native structs (function tables, the descriptor) hold pointers; their
 *   layout is checked per data model (ILP32, LP64);
 * - functions take and return only int32_t/uint32_t and pointers; 64-bit
 *   values and structs are passed through pointers, never by value. */
#ifndef REP4_FOUNDATION_DRAFT_H
#define REP4_FOUNDATION_DRAFT_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define REP4_STATIC_ASSERT(condition, message) static_assert(condition, message)
extern "C" {
#else
#define REP4_STATIC_ASSERT(condition, message) _Static_assert(condition, message)
#endif

#define REP4_ABI UINT32_C(4)

/* Status codes: one space for every service. Unknown negative values from a
 * newer firmware must be treated as a generic failure. */
#define REP_OK INT32_C(0)
#define REP_ERR_INVALID INT32_C(-1)
#define REP_ERR_STALE INT32_C(-2)
#define REP_ERR_UNSUPPORTED INT32_C(-3)
#define REP_ERR_UNAVAILABLE INT32_C(-4)
#define REP_ERR_BUSY INT32_C(-5)
#define REP_ERR_LIMIT INT32_C(-6)
#define REP_ERR_STOPPING INT32_C(-7)
#define REP_ERR_DENIED INT32_C(-8)
#define REP_ERR_NO_MEMORY INT32_C(-9)
#define REP_ERR_IO INT32_C(-10)
#define REP_ERR_CANCELLED INT32_C(-11)
#define REP_ERR_TIMEOUT INT32_C(-12)

typedef uint32_t rep_handle_t; /* opaque; 0 is never a valid handle */

/* Service IDs: permanent, never reused (device-services.md §6). */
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

/* Service presence on this device. */
#define REP_SVC_ABSENT UINT16_C(0)
#define REP_SVC_PRESENT UINT16_C(1)
#define REP_SVC_UNAVAILABLE UINT16_C(2)

/* Permission of this application for the service. */
#define REP_PERM_NOT_REQUIRED UINT16_C(0)
#define REP_PERM_GRANTED UINT16_C(1)
#define REP_PERM_NOT_DECLARED UINT16_C(2)
#define REP_PERM_DENIED_BY_USER UINT16_C(3)
#define REP_PERM_DISABLED_GLOBALLY UINT16_C(4)

/* ---- data structs: identical layout on every target ---- */

typedef struct {
    uint32_t struct_size;   /* in: caller's buffer size; out: bytes written */
    uint32_t service;
    uint16_t state;         /* REP_SVC_* */
    uint16_t reason;        /* REP_REASON_* when UNAVAILABLE */
    uint16_t major_min;     /* oldest supported contract major */
    uint16_t major_max;     /* newest supported contract major */
    uint16_t minor_of_max;  /* minor revision of major_max */
    uint16_t permission;    /* REP_PERM_* for this application */
    uint32_t features[2];   /* feature bits available now */
    uint32_t reserved;      /* 0 */
} rep_service_info_t;

#define REP_EVENT_DATA_SIZE 24U
#define REP_EVENT_F_GUARANTEED UINT32_C(1)
#define REP_EVENT_F_COALESCED UINT32_C(2)
#define REP_EVENT_F_DROPPED UINT32_C(4) /* earlier lossy events of this source were dropped */
#define REP_EVENT_F_GAP UINT32_C(8)     /* delivery was paused (suspend, sleep) */
#define REP_EVENT_F_TERMINAL UINT32_C(16) /* last event for this handle */

/* Kinds 0x0001..0x00FF have the same meaning in every service. */
#define REP_EVENT_SERVICE_STATE UINT16_C(0x0001)
#define REP_EVENT_AVAILABLE UINT16_C(0x0002)
#define REP_EVENT_REVOKED UINT16_C(0x0003)
#define REP_EVENT_COMPLETED UINT16_C(0x0004)
#define REP_EVENT_EXPIRED UINT16_C(0x0005)

typedef struct {
    uint16_t service;
    uint16_t kind;
    uint32_t flags;          /* REP_EVENT_F_* */
    rep_handle_t handle;     /* 0 when the event concerns no handle */
    uint32_t revision;       /* source revision, increases per change */
    uint32_t correlation;    /* operation or gesture id, 0 if none */
    uint32_t payload_length; /* 0..REP_EVENT_DATA_SIZE */
    uint64_t monotonic_us;   /* when the reported state held */
    int32_t status;          /* COMPLETED / REVOKED: final status or reason */
    uint32_t dropped;        /* with F_DROPPED: events lost since the last delivery */
    uint8_t data[REP_EVENT_DATA_SIZE];
} rep_event_v4_t;

typedef struct {
    uint32_t struct_size;
    uint32_t event_queue_capacity;
    uint32_t max_operations;    /* in flight per instance, all services */
    uint32_t max_handles;       /* open handles per instance, all services */
    uint32_t callback_budget_us;
    uint32_t timer_min_period_us;
    uint32_t timer_quota;
    uint32_t heap_quota_bytes;
    uint32_t alloc_alignment;   /* minimum alignment of core alloc() */
    uint32_t reserved[3];       /* 0 */
} rep_limits_t;

typedef struct {
    uint32_t struct_size;
    uint32_t abi;               /* REP4_ABI */
    uint32_t flags;             /* REP_SYS_F_24H, REP_SYS_F_METRIC */
    uint32_t reserved;
    char firmware_version[32];  /* UTF-8, NUL-terminated */
    char locale[16];            /* BCP 47, NUL-terminated */
} rep_system_info_t;

typedef struct {
    uint32_t abi;               /* REP4_ABI */
    uint32_t struct_size;
    uint32_t instance;
    uint32_t reserved;
} rep_context_v4_t;

/* ---- native structs: pointers; layout per data model ---- */

typedef struct {
    uint32_t service;
    uint16_t major;
    uint16_t minor;
    uint32_t struct_size;       /* bytes of the whole table */
    uint32_t reserved;
} rep_table_header_t;

typedef struct rep_core_v1 {
    rep_table_header_t header;  /* service CORE, major 1 */
    int32_t (*service_info)(uint32_t instance, uint32_t service, rep_service_info_t *out);
    int32_t (*service_get)(uint32_t instance, uint32_t service, uint32_t major,
                           uint32_t min_minor, const void **out_table);
    int32_t (*limits)(uint32_t instance, rep_limits_t *out);
    int32_t (*system_info)(uint32_t instance, rep_system_info_t *out);
    int32_t (*log)(uint32_t instance, uint32_t level, const char *text, uint32_t length);
    int32_t (*monotonic_us)(uint32_t instance, uint64_t *out);
    int32_t (*alloc)(uint32_t instance, uint32_t bytes, void **out);
    int32_t (*release)(uint32_t instance, void *pointer);
    int32_t (*timer_start)(uint32_t instance, uint32_t period_us, uint32_t flags,
                           rep_handle_t *out);
    int32_t (*handle_close)(uint32_t instance, rep_handle_t handle);
} rep_core_v1_t;

typedef int32_t (*rep_callback_v4_t)(const rep_context_v4_t *context);
typedef struct {
    uint32_t abi;               /* REP4_ABI */
    uint32_t struct_size;
    rep_callback_v4_t init;
    rep_callback_v4_t start;
    int32_t (*on_event)(const rep_context_v4_t *context, const rep_event_v4_t *event);
    rep_callback_v4_t suspend;
    rep_callback_v4_t resume;
    rep_callback_v4_t stop;
    rep_callback_v4_t destroy;
} rep_descriptor_v4_t;

/* The only symbol an ABI 4 ELF defines for the loader; it imports none. */
const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *core);

/* Data structs: one expected layout for all targets. */
REP4_STATIC_ASSERT(sizeof(rep_service_info_t) == 32, "service info");
REP4_STATIC_ASSERT(offsetof(rep_service_info_t, features) == 20, "service info features");
REP4_STATIC_ASSERT(sizeof(rep_event_v4_t) == 64, "event");
REP4_STATIC_ASSERT(offsetof(rep_event_v4_t, monotonic_us) == 24, "event time");
REP4_STATIC_ASSERT(offsetof(rep_event_v4_t, data) == 40, "event data");
REP4_STATIC_ASSERT(sizeof(rep_limits_t) == 48, "limits");
REP4_STATIC_ASSERT(sizeof(rep_system_info_t) == 64, "system info");
REP4_STATIC_ASSERT(sizeof(rep_context_v4_t) == 16, "context");
REP4_STATIC_ASSERT(sizeof(rep_table_header_t) == 16, "table header");

#ifdef __cplusplus
}
#endif
#endif
