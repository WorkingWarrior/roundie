#include "audio_diagnostics.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_DEV_AUDIO
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "roundie_audio.h"

/* MIC: a task records through the system capture path, optionally while the
 * speaker plays a tone, and keeps per-channel statistics for MICRESULT.
 * Samples of the first SETTLE_MS are left out (0: the capture path drops its
 * own warm-up; "dc" shows what remains). Tone level by
 * Goertzel over blocks of GOERTZEL_BLOCK samples, as an amplitude in LSB. */
#define SETTLE_MS 0U
#define GOERTZEL_BLOCK 1024U
#define DC_BLOCK_MS 32U /* MICRESULT "dc": channel means over the first DC_BLOCKS blocks from the open */
#define DC_BLOCKS 16U

typedef struct {
    double sum;
    double square_sum;
    double tone_sum; /* sum of block amplitudes */
    uint32_t blocks;
    double s1;
    double s2;
    uint32_t in_block;
    uint16_t peak;
} mic_channel_t;

static struct {
    uint32_t rate;
    uint32_t channels;
    uint32_t duration_ms;
    uint32_t tone_hz;
    uint32_t volume;
    bool running;
    bool done;
    int error;
    int tone_error;
    uint32_t samples; /* per channel, after the settle time */
    uint32_t first_chunk_us;
    uint32_t overruns;
    uint32_t frames;
    uint32_t end_reason;
    int32_t dc_sum[DC_BLOCKS][2];
    char registers[2 * 16 + 1]; /* ES7210 0x01, 0x06, 0x40..0x4C during the run */
    mic_channel_t channel[2];
} mic;

/* MICW: register writes applied by the next MIC run, a quarter into its settle time. */
static uint8_t mic_writes[4][2];
static uint32_t mic_write_count;

/* MICDUMP: the first DUMP_FRAMES frames after the settle time, both channels. */
#define DUMP_FRAMES 1024U
#define DUMP_PART 48U
static int16_t mic_dump[DUMP_FRAMES][2];
static uint32_t mic_dumped;

static const uint8_t mic_registers[] = {0x01, 0x06, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
                                        0x4A, 0x4B, 0x4C};

static _Atomic uint32_t mic_end_reason;
static bool mic_alive(uint32_t context)
{
    (void)context;
    return true;
}
static void mic_chunk(uint32_t context, const roundie_audio_capture_info_t *info)
{
    (void)context;
    (void)info;
}
static void mic_ended(uint32_t context, uint32_t reason, uint32_t overruns, uint32_t frames)
{
    (void)context;
    (void)overruns;
    (void)frames;
    atomic_store(&mic_end_reason, reason);
}
static const roundie_audio_capture_client_t mic_client = {mic_alive, mic_chunk, mic_ended};

static void mic_add(mic_channel_t *channel, int16_t sample, double coefficient)
{
    double value = sample;
    channel->sum += value;
    channel->square_sum += value * value;
    uint16_t magnitude = sample == INT16_MIN ? 32767U : (uint16_t)(sample < 0 ? -sample : sample);
    if (magnitude > channel->peak) {
        channel->peak = magnitude;
    }
    double s0 = value + coefficient * channel->s1 - channel->s2;
    channel->s2 = channel->s1;
    channel->s1 = s0;
    channel->in_block++;
    if (channel->in_block == GOERTZEL_BLOCK) {
        double power = channel->s1 * channel->s1 + channel->s2 * channel->s2 - coefficient * channel->s1 * channel->s2;
        channel->tone_sum += 2.0 * sqrt(power > 0.0 ? power : 0.0) / GOERTZEL_BLOCK;
        channel->blocks++;
        channel->s1 = 0.0;
        channel->s2 = 0.0;
        channel->in_block = 0;
    }
}

static void mic_task(void *unused)
{
    (void)unused;
    const uint32_t frame_bytes = mic.channels * sizeof(int16_t);
    int16_t *buffer = heap_caps_malloc(4096, MALLOC_CAP_8BIT);
    roundie_audio_capture_t capture = 0;
    atomic_store(&mic_end_reason, 0);
    int64_t opened = esp_timer_get_time();
    esp_err_t error = buffer == NULL ? ESP_ERR_NO_MEM :
        roundie_audio_capture_open(ROUNDIE_AUDIO_OWNER_DIAGNOSTIC, mic.rate, (uint8_t)mic.channels, &mic_client, 0,
                                   &capture);
    mic.error = (int)error;
    double coefficient = 2.0 * cos(2.0 * M_PI * (double)mic.tone_hz / (double)mic.rate);
    uint32_t settle_frames = mic.rate * SETTLE_MS / 1000U;
    uint32_t total_frames = mic.rate * mic.duration_ms / 1000U + settle_frames;
    uint32_t frames_seen = 0;
    bool tone_started = mic.tone_hz == 0;
    int64_t deadline = opened + ((int64_t)mic.duration_ms + SETTLE_MS + 2000) * 1000;
    while (error == ESP_OK && frames_seen < total_frames && esp_timer_get_time() < deadline &&
           atomic_load(&mic_end_reason) == 0) {
        int32_t got = roundie_audio_capture_read(capture, buffer, 4096);
        if (got < 0) {
            mic.error = (int)ESP_FAIL;
            break;
        }
        if (got == 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (mic.first_chunk_us == 0) {
            mic.first_chunk_us = (uint32_t)(esp_timer_get_time() - opened);
        }
        uint32_t frames = (uint32_t)got / frame_bytes;
        for (uint32_t frame = 0; frame < frames; frame++) {
            uint32_t block = frames_seen / (mic.rate * DC_BLOCK_MS / 1000U);
            if (block < DC_BLOCKS) {
                mic.dc_sum[block][0] += buffer[frame * mic.channels];
                mic.dc_sum[block][1] += buffer[frame * mic.channels + mic.channels - 1U];
            }
            if (frames_seen >= settle_frames && mic_dumped < DUMP_FRAMES) {
                mic_dump[mic_dumped][0] = buffer[frame * mic.channels];
                mic_dump[mic_dumped][1] = buffer[frame * mic.channels + mic.channels - 1U];
                mic_dumped++;
            }
            if (frames_seen >= settle_frames && frames_seen < total_frames) {
                for (uint32_t channel = 0; channel < mic.channels; channel++) {
                    mic_add(&mic.channel[channel], buffer[frame * mic.channels + channel], coefficient);
                }
                mic.samples++;
            }
            frames_seen++;
        }
        if (mic_write_count > 0 && frames_seen >= settle_frames / 4U) {
            for (uint32_t index = 0; index < mic_write_count; index++) {
                (void)roundie_audio_capture_write_register(mic_writes[index][0], mic_writes[index][1]);
            }
            mic_write_count = 0;
        }
        if (mic.registers[0] == '\0' && frames_seen >= settle_frames) {
            for (size_t index = 0; index < sizeof(mic_registers); index++) {
                uint8_t value = 0;
                if (roundie_audio_capture_read_register(mic_registers[index], &value) != ESP_OK) {
                    value = 0xEE;
                }
                snprintf(mic.registers + 2 * index, 3, "%02x", value);
            }
        }
        if (!tone_started && frames_seen >= settle_frames / 2U) {
            /* The tone covers the measured window: it starts before the settle time ends. */
            mic.tone_error = (int)roundie_audio_play_tone(mic.tone_hz, mic.duration_ms + SETTLE_MS + 200U,
                                                          (uint8_t)mic.volume);
            tone_started = true;
        }
    }
    roundie_audio_capture_info_t info;
    if (capture != 0 && roundie_audio_capture_info(capture, &info)) {
        mic.overruns = info.overruns;
        mic.frames = info.frames;
    }
    if (capture != 0) {
        roundie_audio_capture_end(capture, ROUNDIE_AUDIO_END_CLOSED);
        (void)roundie_audio_release_owner(ROUNDIE_AUDIO_OWNER_DIAGNOSTIC, 500);
    }
    mic.end_reason = atomic_load(&mic_end_reason);
    heap_caps_free(buffer);
    mic.done = true;
    mic.running = false;
    vTaskDelete(NULL);
}

static esp_err_t mic_start(const char *arguments)
{
    char *end = NULL;
    long values[5];
    const char *cursor = arguments;
    for (int index = 0; index < 5; index++) {
        values[index] = strtol(cursor, &end, 10);
        if (end == cursor || (index < 4 && *end != ' ') || (index == 4 && *end != '\0') || values[index] < 0) {
            return ESP_ERR_INVALID_ARG;
        }
        cursor = end + 1;
    }
    if (mic.running || values[1] < 1 || values[1] > 2 || values[2] < 100 || values[2] > 10000 || values[0] < 1000 || values[0] > 48000) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(&mic, 0, sizeof(mic));
    mic_dumped = 0;
    mic.rate = (uint32_t)values[0];
    mic.channels = (uint32_t)values[1];
    mic.duration_ms = (uint32_t)values[2];
    mic.tone_hz = (uint32_t)values[3];
    mic.volume = (uint32_t)values[4];
    mic.running = true;
    if (xTaskCreate(mic_task, "mic_test", 4096, NULL, 2, NULL) != pdPASS) {
        mic.running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void mic_result(const char *id)
{
    char reply[1000];
    int out = snprintf(reply, sizeof(reply),
        "\n!RA1 %s 0 {\"running\":%u,\"done\":%u,\"error\":%d,\"tone_error\":%d,\"rate\":%u,\"channels\":%u,"
        "\"ms\":%u,\"tone_hz\":%u,\"samples\":%u,\"first_chunk_us\":%u,\"overruns\":%u,\"frames\":%u,"
        "\"end\":%u,\"regs\":\"%s\",\"ch\":[",
        id, mic.running, mic.done, mic.error, mic.tone_error, (unsigned)mic.rate, (unsigned)mic.channels,
        (unsigned)mic.duration_ms, (unsigned)mic.tone_hz, (unsigned)mic.samples, (unsigned)mic.first_chunk_us,
        (unsigned)mic.overruns, (unsigned)mic.frames, (unsigned)mic.end_reason, mic.registers);
    for (uint32_t channel = 0; channel < mic.channels && channel < 2U && out > 0 && (size_t)out < sizeof(reply); channel++) {
        const mic_channel_t *stats = &mic.channel[channel];
        double count = mic.samples > 0 ? (double)mic.samples : 1.0;
        double mean = stats->sum / count;
        double variance = stats->square_sum / count - mean * mean;
        double tone = stats->blocks > 0 ? stats->tone_sum / stats->blocks : 0.0;
        out += snprintf(reply + out, sizeof(reply) - (size_t)out,
                        "%s{\"mean\":%.1f,\"rms\":%.1f,\"peak\":%u,\"tone\":%.1f}", channel == 0 ? "" : ",",
                        mean, sqrt(variance > 0.0 ? variance : 0.0), stats->peak, tone);
    }
    if (out > 0 && (size_t)out < sizeof(reply)) {
        out += snprintf(reply + out, sizeof(reply) - (size_t)out, "],\"dc\":[");
    }
    int32_t block_frames = (int32_t)(mic.rate * DC_BLOCK_MS / 1000U);
    for (uint32_t block = 0; block < DC_BLOCKS && out > 0 && (size_t)out < sizeof(reply); block++) {
        out += snprintf(reply + out, sizeof(reply) - (size_t)out, "%s[%d,%d]", block == 0 ? "" : ",",
                        (int)(mic.dc_sum[block][0] / block_frames), (int)(mic.dc_sum[block][1] / block_frames));
    }
    if (out > 0 && (size_t)out < sizeof(reply)) {
        out += snprintf(reply + out, sizeof(reply) - (size_t)out, "]}\n");
    }
    if (out > 0 && (size_t)out < sizeof(reply)) {
        usb_serial_jtag_write_bytes(reply, (size_t)out, pdMS_TO_TICKS(100));
    }
}

void roundie_audio_command(char *line, bool discard)
{
    char id[9] = "00000000";
    esp_err_t error = ESP_ERR_INVALID_ARG;
    size_t length = strlen(line);
    if (length >= 14 && memcmp(line, "!RA1 ", 5) == 0 && line[13] == ' ') {
        bool valid_id = true;
        for (size_t index = 5; index < 13; index++) {
            valid_id = valid_id && ((line[index] >= '0' && line[index] <= '9') ||
                                    (line[index] >= 'a' && line[index] <= 'f'));
        }
        if (valid_id) {
            memcpy(id, line + 5, 8);
        }
        const char *operation = line + 14;
        if (!valid_id || discard || length >= 64) {
            error = ESP_ERR_INVALID_ARG;
        } else if (strcmp(operation, "STATUS") == 0) {
            error = ESP_OK;
        } else if (strcmp(operation, "STOP") == 0) {
            roundie_audio_stop();
            error = ESP_OK;
        } else if (strcmp(operation, "RELEASE") == 0) {
            /* Releases the self-test stream as an application unload would. */
            error = roundie_audio_release_owner(ROUNDIE_AUDIO_OWNER_DIAGNOSTIC, 500) ? ESP_OK : ESP_ERR_TIMEOUT;
        } else if (strncmp(operation, "STREAM ", 7) == 0) {
            /* STREAM <hz> <ms> <volume> <stall ms>: a producer writes a tone into a stream. */
            char *end = NULL;
            long frequency = strtol(operation + 7, &end, 10);
            long duration = end != NULL && *end == ' ' ? strtol(end + 1, &end, 10) : -1;
            long volume = end != NULL && *end == ' ' ? strtol(end + 1, &end, 10) : -1;
            long stall = end != NULL && *end == ' ' ? strtol(end + 1, &end, 10) : -1;
            if (end == NULL || *end != '\0' || frequency < 0 || duration < 0 || volume < 0 || stall < 0) {
                error = ESP_ERR_INVALID_ARG;
            } else {
                error = roundie_audio_stream_selftest((uint32_t)frequency, (uint32_t)duration,
                                                      (uint8_t)(volume > 255 ? 255 : volume), (uint32_t)stall);
            }
        } else if (strncmp(operation, "MELODY ", 7) == 0) {
            char *end = NULL;
            long volume = strtol(operation + 7, &end, 10);
            error = end != NULL && *end == '\0' && volume >= 0 ?
                roundie_audio_play_melody((uint8_t)(volume > 255 ? 255 : volume)) : ESP_ERR_INVALID_ARG;
        } else if (strcmp(operation, "REGS") == 0) {
            /* Codec registers 0x00..0x45 as hex, for comparing with the datasheet. */
            char dump[2 * 0x46 + 1];
            for (unsigned reg = 0; reg < 0x46; reg++) {
                uint8_t value = 0xff;
                if (roundie_audio_read_register((uint8_t)reg, &value) != ESP_OK) {
                    memcpy(dump, "READFAIL", 8);
                    dump[8] = '\0';
                    break;
                }
                snprintf(dump + 2 * reg, 3, "%02x", value);
            }
            char reply[2 * 0x46 + 64];
            int out = snprintf(reply, sizeof(reply), "\n!RA1 %s 0 {\"regs\":\"%s\"}\n", id, dump);
            if (out > 0 && (size_t)out < sizeof(reply)) {
                usb_serial_jtag_write_bytes(reply, (size_t)out, pdMS_TO_TICKS(100));
            }
            return;
        } else if (strncmp(operation, "MIC ", 4) == 0) {
            /* MIC <rate> <channels> <ms> <tone hz, 0: none> <tone volume> */
            error = mic_start(operation + 4);
        } else if (strncmp(operation, "MICW ", 5) == 0) {
            char *end = NULL;
            long reg = strtol(operation + 5, &end, 16);
            long value = end != NULL && *end == ' ' ? strtol(end + 1, &end, 16) : -1;
            if (end == NULL || *end != '\0' || reg < 0 || reg > 0xFF || value < 0 || value > 0xFF || mic_write_count >= 4U || mic.running) {
                error = ESP_ERR_INVALID_ARG;
            } else {
                mic_writes[mic_write_count][0] = (uint8_t)reg;
                mic_writes[mic_write_count][1] = (uint8_t)value;
                mic_write_count++;
                error = ESP_OK;
            }
        } else if (strncmp(operation, "MICDUMP ", 8) == 0) {
            /* MICDUMP <part>: DUMP_PART frames as 8 hex digits each, left then right. */
            char *end = NULL;
            long part = strtol(operation + 8, &end, 10);
            if (end == NULL || *end != '\0' || part < 0 || (uint32_t)part >= DUMP_FRAMES / DUMP_PART || mic.running) {
                error = ESP_ERR_INVALID_ARG;
            } else {
                char reply[8U * DUMP_PART + 64U];
                int out = snprintf(reply, sizeof(reply), "\n!RA1 %s 0 {\"dump\":\"", id);
                for (uint32_t frame = 0; frame < DUMP_PART && out > 0 && (size_t)out < sizeof(reply); frame++) {
                    uint32_t index = (uint32_t)part * DUMP_PART + frame;
                    out += snprintf(reply + out, sizeof(reply) - (size_t)out, "%04x%04x", (uint16_t)mic_dump[index][0],
                                    (uint16_t)mic_dump[index][1]);
                }
                if (out > 0 && (size_t)out < sizeof(reply)) {
                    out += snprintf(reply + out, sizeof(reply) - (size_t)out, "\"}\n");
                }
                if (out > 0 && (size_t)out < sizeof(reply)) {
                    usb_serial_jtag_write_bytes(reply, (size_t)out, pdMS_TO_TICKS(100));
                }
                return;
            }
        } else if (strcmp(operation, "MICRESULT") == 0) {
            if (mic.rate != 0U) { /* 0: no recording was ever started */
                mic_result(id);
                return;
            }
            error = ESP_ERR_INVALID_STATE;
        } else if (strncmp(operation, "TONE ", 5) == 0) {
            char *end = NULL;
            long frequency = strtol(operation + 5, &end, 10);
            long duration = end != NULL && *end == ' ' ? strtol(end + 1, &end, 10) : -1;
            long volume = end != NULL && *end == ' ' ? strtol(end + 1, &end, 10) : -1;
            if (end == NULL || *end != '\0' || frequency < 0 || duration < 0 || volume < 0) {
                error = ESP_ERR_INVALID_ARG;
            } else {
                error = roundie_audio_play_tone((uint32_t)frequency, (uint32_t)duration, (uint8_t)(volume > 255 ? 255 : volume));
            }
        }
    }
    roundie_audio_status_t status;
    roundie_audio_status(&status);
    char response[600];
    int length_out = snprintf(response, sizeof(response),
        "\n!RA1 %s %d {\"ready\":%u,\"step\":\"%s\",\"error\":%d,\"ack\":%u,\"id\":\"%02x%02x%02x\","
        "\"playing\":%u,\"plays\":%u,\"errors\":%u,\"volume\":%u,\"cap\":%u,"
        "\"stream\":%u,\"phase\":%u,\"ring\":%u,\"underruns\":%u,\"pauses\":%u,\"master\":%u,"
        "\"mic_ready\":%u,\"mic_step\":\"%s\",\"mic_ack\":%u,\"mic_id\":\"%02x%02x\",\"mics\":%u,"
        "\"capture\":%u,\"captures\":%u,\"mic_overruns\":%u,\"mic_errors\":%u}\n",
        id, (int)error, status.initialized, status.init_step != NULL ? status.init_step : "none",
        (int)status.init_error, status.codec_ack, status.codec_id[0], status.codec_id[1], status.codec_id[2],
        status.playing || roundie_audio_busy(), (unsigned)status.plays, (unsigned)status.errors,
        status.last_volume, (unsigned)ROUNDIE_AUDIO_MAX_PERCENT, status.stream_open, status.stream_phase,
        (unsigned)status.ring_used, (unsigned)status.underruns, (unsigned)status.pauses,
        status.master_percent, status.capture_ready, status.capture_step != NULL ? status.capture_step : "none",
        status.capture_ack, status.capture_id[0], status.capture_id[1], status.microphones, status.capture_open,
        (unsigned)status.captures, (unsigned)status.capture_overruns, (unsigned)status.capture_errors);
    if (length_out > 0 && (size_t)length_out < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)length_out, pdMS_TO_TICKS(100));
    }
}
#else
void roundie_audio_command(char *line, bool discard)
{
    (void)line;
    (void)discard;
}
#endif
