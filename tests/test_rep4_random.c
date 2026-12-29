/* Host test of the pure part of the ABI 4 random service. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/random4_state.h"

static const uint32_t *script;
static uint32_t calls;

static void scripted(void *buffer, size_t length)
{
    assert(length == sizeof(uint32_t));
    memcpy(buffer, &script[calls++], length);
}

static int32_t draw_from(const uint32_t *values, int32_t minimum, int32_t maximum)
{
    script = values;
    calls = 0;
    return rep4_random_uniform(scripted, minimum, maximum);
}

int main(void)
{
    /* One value: the range of one. */
    assert(draw_from((const uint32_t[]){12345}, 7, 7) == 7 && calls == 1);
    /* 2^32 mod 6 = 4: draws below 4 are drawn again. */
    assert(draw_from((const uint32_t[]){0, 3, 4}, 1, 6) == 5 && calls == 3);
    assert(draw_from((const uint32_t[]){UINT32_MAX}, 1, 6) == 4 && calls == 1); /* 4294967295 % 6 = 3 */
    /* A power of two rejects nothing. */
    assert(draw_from((const uint32_t[]){0}, -2, 1) == -2 && calls == 1);
    assert(draw_from((const uint32_t[]){7}, -2, 1) == 1 && calls == 1);
    /* The full int32 range. */
    assert(draw_from((const uint32_t[]){0}, INT32_MIN, INT32_MAX) == INT32_MIN);
    assert(draw_from((const uint32_t[]){UINT32_MAX}, INT32_MIN, INT32_MAX) == INT32_MAX);
    puts("rep4 random: ok");
    return 0;
}
