#include "roundie_network_policy.h"

static bool usable(const roundie_network_inputs_t *inputs)
{
    return inputs->enabled && !inputs->blocked && inputs->networks > 0u;
}

static bool passed(uint32_t now_ms, uint32_t deadline_ms)
{
    return (int32_t)(now_ms - deadline_ms) >= 0;
}

static roundie_network_action_t stop(roundie_network_policy_t *policy)
{
    policy->radio = false;
    policy->online = false;
    policy->lingering = false;
    return ROUNDIE_NETWORK_DO_STOP;
}

static roundie_network_action_t fail(roundie_network_policy_t *policy, const roundie_network_inputs_t *inputs)
{
    policy->failed = true;
    policy->failed_request = inputs->request;
    return stop(policy);
}

static void expect_connection(roundie_network_policy_t *policy, uint32_t now_ms, uint8_t index)
{
    policy->index = index;
    policy->online = false;
    policy->lingering = false;
    policy->deadline_ms = now_ms + ROUNDIE_NETWORK_CONNECT_MS;
}

roundie_network_action_t roundie_network_policy_step(roundie_network_policy_t *policy, uint32_t now_ms,
                                                    const roundie_network_inputs_t *inputs, uint32_t events)
{
    /* A new request, another list or another switch position tries again. */
    if (policy->failed && (inputs->request != policy->failed_request || inputs->generation != policy->generation ||
                           !inputs->enabled)) {
        policy->failed = false;
    }
    if (!policy->radio) {
        policy->generation = inputs->generation;
        if (!inputs->wanted || !usable(inputs) || policy->failed) {
            return ROUNDIE_NETWORK_DO_NOTHING;
        }
        policy->radio = true;
        policy->since_ms = now_ms;
        expect_connection(policy, now_ms, 0);
        return ROUNDIE_NETWORK_DO_START;
    }
    if (!usable(inputs) || inputs->generation != policy->generation) {
        return stop(policy);
    }
    if ((events & ROUNDIE_NETWORK_EVENT_RADIO_ERROR) != 0u) {
        return fail(policy, inputs);
    }
    if (!policy->online) {
        if (!inputs->wanted) {
            return stop(policy);
        }
        /* Both at once have no order: a lost link wins, a reconnect costs
         * little and a false ONLINE is never corrected. */
        if (events == ROUNDIE_NETWORK_EVENT_GOT_IP) {
            policy->online = true;
            return ROUNDIE_NETWORK_DO_NOTHING;
        }
        if ((events & ROUNDIE_NETWORK_EVENT_DISCONNECTED) != 0u || passed(now_ms, policy->deadline_ms)) {
            uint8_t next = (uint8_t)(policy->index + 1u);
            if (next >= inputs->networks) {
                if (passed(now_ms, policy->since_ms + ROUNDIE_NETWORK_CONNECT_MS)) {
                    return fail(policy, inputs);
                }
                next = 0;
            }
            expect_connection(policy, now_ms, next);
            return ROUNDIE_NETWORK_DO_CONNECT;
        }
        return ROUNDIE_NETWORK_DO_NOTHING;
    }
    if ((events & ROUNDIE_NETWORK_EVENT_DISCONNECTED) != 0u) {
        if (!inputs->wanted) {
            return stop(policy);
        }
        policy->since_ms = now_ms;
        expect_connection(policy, now_ms, 0);
        return ROUNDIE_NETWORK_DO_CONNECT;
    }
    if (inputs->wanted) {
        policy->lingering = false;
    } else if (!policy->lingering) {
        policy->lingering = true;
        policy->deadline_ms = now_ms + ROUNDIE_NETWORK_LINGER_MS;
    } else if (passed(now_ms, policy->deadline_ms)) {
        return stop(policy);
    }
    return ROUNDIE_NETWORK_DO_NOTHING;
}

roundie_network_state_t roundie_network_policy_state(const roundie_network_policy_t *policy,
                                                     const roundie_network_inputs_t *inputs)
{
    if (!inputs->enabled) {
        return ROUNDIE_NETWORK_DISABLED;
    }
    if (inputs->networks == 0u) {
        return ROUNDIE_NETWORK_NO_CONFIG;
    }
    if (policy->radio) {
        return policy->online ? ROUNDIE_NETWORK_ONLINE : ROUNDIE_NETWORK_CONNECTING;
    }
    return policy->failed ? ROUNDIE_NETWORK_FAILED : ROUNDIE_NETWORK_IDLE;
}

uint32_t roundie_network_policy_wait_ms(const roundie_network_policy_t *policy, uint32_t now_ms)
{
    if (!policy->radio || (policy->online && !policy->lingering)) {
        return UINT32_MAX;
    }
    return passed(now_ms, policy->deadline_ms) ? 0u : policy->deadline_ms - now_ms;
}
