/* ABI 4 random service v1 (docs/device-services.md section 12.13). */
#include "manager_private.h"
#include "random4_state.h"
#include "roundie_elf_random.h"

static roundie_elf_random_source_t random_source;

static int32_t random_fill(uint32_t instance, void *buffer, uint32_t length)
{
    if (length == 0 || length > REP_RANDOM_MAX || !roundie_elf_app_range(instance, buffer, length, true)) {
        return REP_ERR_INVALID;
    }
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    random_source(buffer, length);
    return REP_OK;
}

static int32_t random_uniform(uint32_t instance, int32_t minimum, int32_t maximum, int32_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0 ||
        minimum > maximum) {
        return REP_ERR_INVALID;
    }
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    *out = rep4_random_uniform(random_source, minimum, maximum);
    return REP_OK;
}

static const rep_random_service_v1_t random4_table = {
    {REP_SVC_RANDOM, 1, 0, sizeof(rep_random_service_v1_t), 0},
    random_fill,
    random_uniform,
};

void roundie_elf_random4_configure(roundie_elf_random_source_t source)
{
    if (source != NULL && roundie_elf_service_add(REP_SVC_RANDOM, 0, 0, &random4_table, NULL)) {
        random_source = source;
    }
}
