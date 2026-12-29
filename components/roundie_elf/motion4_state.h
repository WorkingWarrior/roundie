#pragma once
/* Pure state of the ABI 4 motion service (docs/device-services.md section
 * 12.9, rep/rep4_motion.h): admission, demand and samples. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4_motion.h"
#include "roundie_elf_motion.h"

typedef struct {
    rep_motion_info_t info;   /* configured once */
    bool held;                /* a subscription was granted */
    uint32_t instance;
    rep_handle_t handle;
    uint32_t sensors;         /* granted sensors */
    uint32_t period_us;       /* granted period */
    bool paused;              /* the instance is suspended */
    bool gap;                 /* the next sample follows a pause */
    uint32_t sequence;
    bool latest_valid;
    rep_motion_sample_t latest;
} rep4_motion_t;

void rep4_motion_configure(rep4_motion_t *motion, const roundie_elf_motion_config_t *config);
/* Checks a subscription request; writes the granted period. `open` says
 * whether the held subscription is still open (a closed one is released). */
int32_t rep4_motion_admit(rep4_motion_t *motion, uint32_t sensors, uint32_t period_us, bool open,
                          uint32_t *granted_us);
void rep4_motion_hold(rep4_motion_t *motion, uint32_t instance, rep_handle_t handle, uint32_t sensors,
                      uint32_t period_us);
void rep4_motion_release(rep4_motion_t *motion);
/* Suspend (true) and resume (false) of the instance. */
void rep4_motion_pause(rep4_motion_t *motion, bool paused);
/* The sensors to run now: 0 without an open, unpaused subscription. */
uint32_t rep4_motion_demand(rep4_motion_t *motion, bool open, uint32_t *period_us);
/* Records a reading for the subscription; false (nothing to post) without
 * demand. Only the granted sensors are reported. */
bool rep4_motion_sample(rep4_motion_t *motion, const roundie_elf_motion_sample_t *sample, rep_event_v4_t *event);
