#include "rep4_struct.h"
#include <stddef.h>
#include <string.h>
#include "rep/rep4.h"

uint32_t rep4_struct_size(const void *application)
{
    uint32_t size;
    memcpy(&size, application, sizeof(size));
    return size;
}

int32_t rep4_struct_read(const void *application, uint32_t first_size, void *known, uint32_t known_size)
{
    if (application == NULL || known == NULL || first_size < sizeof(uint32_t) || first_size > known_size) {
        return REP_ERR_INVALID;
    }
    uint32_t size = rep4_struct_size(application);
    if (size < first_size) {
        return REP_ERR_INVALID;
    }
    const uint8_t *bytes = application;
    for (uint32_t i = known_size; i < size; i++) {
        if (bytes[i] != 0) {
            return REP_ERR_UNSUPPORTED;
        }
    }
    uint32_t copied = size < known_size ? size : known_size;
    memset(known, 0, known_size);
    memcpy(known, application, copied);
    return REP_OK;
}

int32_t rep4_struct_write(void *application, uint32_t first_size, const void *known, uint32_t known_size)
{
    if (application == NULL || known == NULL || first_size < sizeof(uint32_t) || first_size > known_size) {
        return REP_ERR_INVALID;
    }
    uint32_t size = rep4_struct_size(application);
    if (size < first_size) {
        return REP_ERR_INVALID;
    }
    uint32_t written = size < known_size ? size : known_size;
    memcpy(application, known, written);
    memset((uint8_t *)application + written, 0, size - written);
    memcpy(application, &written, sizeof(written));
    return REP_OK;
}
