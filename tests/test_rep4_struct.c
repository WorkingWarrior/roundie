/* ABI 4 struct extension rules (components/roundie_elf/rep4_struct.c),
 * conformance test T4 of docs/device-services.md section 16: smaller, equal,
 * larger with zero tail, larger with non-zero tail, on input and output.
 * Reserved fields and unknown input flags are per-call checks, covered by
 * the runtime tests. Host unit test under ASan/UBSan. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rep/rep4.h"
#include "../components/roundie_elf/rep4_struct.h"

/* A firmware struct at version 2 (24 bytes); version 1 was 16 bytes. */
typedef struct {
    uint32_t struct_size;
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t added_d; /* version 2 */
    uint32_t added_e; /* version 2 */
} known_t;
#define FIRST_SIZE 16U

/* Caller buffers, with guard bytes after the declared size. */
typedef struct {
    uint8_t bytes[64];
} buffer_t;

static buffer_t caller(uint32_t size, uint8_t fill)
{
    buffer_t buffer;
    memset(buffer.bytes, fill, sizeof(buffer.bytes));
    memcpy(buffer.bytes, &size, sizeof(size));
    return buffer;
}

static void test_input(void)
{
    known_t known;
    /* Older caller (version 1): prefix read, the rest zero. */
    buffer_t buffer = caller(FIRST_SIZE, 0x11);
    assert(rep4_struct_read(buffer.bytes, FIRST_SIZE, &known, sizeof(known)) == REP_OK);
    assert(known.struct_size == FIRST_SIZE && known.a == 0x11111111 && known.c == 0x11111111);
    assert(known.added_d == 0 && known.added_e == 0);
    /* Same version. */
    buffer = caller(sizeof(known_t), 0x22);
    assert(rep4_struct_read(buffer.bytes, FIRST_SIZE, &known, sizeof(known)) == REP_OK);
    assert(known.added_e == 0x22222222);
    /* Newer caller, zero tail: accepted, tail ignored. */
    buffer = caller(40, 0x33);
    memset(buffer.bytes + sizeof(known_t), 0, 40 - sizeof(known_t));
    assert(rep4_struct_read(buffer.bytes, FIRST_SIZE, &known, sizeof(known)) == REP_OK);
    assert(known.struct_size == 40 && known.added_e == 0x33333333);
    /* Newer caller, any non-zero tail byte: UNSUPPORTED. */
    for (uint32_t i = sizeof(known_t); i < 40; i++) {
        buffer_t tail = buffer;
        tail.bytes[i] = 1;
        assert(rep4_struct_read(tail.bytes, FIRST_SIZE, &known, sizeof(known)) == REP_ERR_UNSUPPORTED);
    }
    /* Smaller than the first version: INVALID. */
    for (uint32_t size = 0; size < FIRST_SIZE; size++) {
        buffer = caller(size, 0x44);
        assert(rep4_struct_read(buffer.bytes, FIRST_SIZE, &known, sizeof(known)) == REP_ERR_INVALID);
    }
    assert(rep4_struct_read(NULL, FIRST_SIZE, &known, sizeof(known)) == REP_ERR_INVALID);
    /* Unaligned caller struct. */
    buffer = caller(0, 0x55);
    uint32_t size = sizeof(known_t);
    memset(buffer.bytes, 0, sizeof(buffer.bytes));
    memcpy(buffer.bytes + 1, &size, sizeof(size));
    buffer.bytes[1 + 20] = 7;
    assert(rep4_struct_read(buffer.bytes + 1, FIRST_SIZE, &known, sizeof(known)) == REP_OK);
    assert(known.added_e == 7);
}

static void test_output(void)
{
    known_t known = {sizeof(known_t), 1, 2, 3, 4, 5};
    /* Older caller: firmware writes the first 16 bytes only. */
    buffer_t buffer = caller(FIRST_SIZE, 0xEE);
    assert(rep4_struct_write(buffer.bytes, FIRST_SIZE, &known, sizeof(known)) == REP_OK);
    known_t view;
    memcpy(&view, buffer.bytes, FIRST_SIZE);
    assert(view.struct_size == FIRST_SIZE && view.a == 1 && view.c == 3);
    for (uint32_t i = FIRST_SIZE; i < sizeof(buffer.bytes); i++) {
        assert(buffer.bytes[i] == 0xEE); /* never beyond the caller's size */
    }
    /* Newer caller: firmware writes what it knows and zero-fills the rest. */
    buffer = caller(40, 0xEE);
    assert(rep4_struct_write(buffer.bytes, FIRST_SIZE, &known, sizeof(known)) == REP_OK);
    memcpy(&view, buffer.bytes, sizeof(view));
    assert(view.struct_size == sizeof(known_t) && view.added_e == 5);
    for (uint32_t i = sizeof(known_t); i < 40; i++) {
        assert(buffer.bytes[i] == 0);
    }
    for (uint32_t i = 40; i < sizeof(buffer.bytes); i++) {
        assert(buffer.bytes[i] == 0xEE);
    }
    /* Too small: INVALID, nothing written. */
    buffer = caller(FIRST_SIZE - 4, 0xEE);
    assert(rep4_struct_write(buffer.bytes, FIRST_SIZE, &known, sizeof(known)) == REP_ERR_INVALID);
    for (uint32_t i = 4; i < sizeof(buffer.bytes); i++) {
        assert(buffer.bytes[i] == 0xEE);
    }
    /* The public output structs of core v1 at their only version. */
    rep_limits_t limits;
    memset(&limits, 0xEE, sizeof(limits));
    limits.struct_size = sizeof(limits);
    rep_limits_t source = {sizeof(rep_limits_t), 8, 16, 32, 50000, 50000, 4, 16384, 4, 518400, {0, 0}};
    assert(rep4_struct_write(&limits, sizeof(rep_limits_t), &source, sizeof(source)) == REP_OK);
    assert(memcmp(&limits, &source, sizeof(limits)) == 0);
}

int main(void)
{
    test_input();
    test_output();
    puts("rep4 struct rules: OK");
    return 0;
}
