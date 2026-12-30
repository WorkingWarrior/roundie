/* ABI 4 event dispatcher (components/roundie_elf/rep4_events.c), conformance
 * test T8 of docs/device-services.md section 16: terminal notices and
 * completions are delivered exactly once; state updates coalesce; delivery
 * follows sequence order; suspend/resume; reset at stop. There is no stream
 * FIFO (X1, decision 2026-12-29).
 * Host unit test under ASan/UBSan. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/rep4_events.h"

static rep4_event_queue_t queue;

static rep_event_v4_t event(uint16_t kind, rep_handle_t handle, uint32_t value)
{
    rep_event_v4_t result;
    memset(&result, 0, sizeof(result));
    result.kind = kind;
    result.handle = handle;
    result.payload_length = sizeof(value);
    memcpy(result.data, &value, sizeof(value));
    return result;
}

static uint32_t value_of(const rep_event_v4_t *delivered)
{
    uint32_t value = 0;
    memcpy(&value, delivered->data, sizeof(value));
    return value;
}

static rep_event_v4_t take(void)
{
    rep_event_v4_t delivered;
    assert(rep4_events_next(&queue, &delivered));
    return delivered;
}

static uint32_t reserve(rep4_record_class_t record_class)
{
    uint32_t index = REP4_EVENT_RECORDS;
    assert(rep4_events_reserve(&queue, record_class, &index) == REP_OK);
    assert(index < REP4_EVENT_RECORDS);
    return index;
}

/* A completion of kind 1 on its own reservation. */
static void post_other(rep_handle_t handle, uint32_t value)
{
    rep_event_v4_t posted = event(1, handle, value);
    assert(rep4_events_post_terminal(&queue, reserve(REP4_RECORD_TERMINAL), &posted) == REP_OK);
}

static void assert_empty(void)
{
    rep_event_v4_t delivered;
    assert(!rep4_events_pending(&queue));
    assert(!rep4_events_next(&queue, &delivered));
}

static void test_terminal_exactly_once(void)
{
    rep4_events_init(&queue);
    uint32_t index = reserve(REP4_RECORD_TERMINAL);
    rep_event_v4_t completion = event(4, 0x10000001, 1);
    assert(rep4_events_post_terminal(&queue, index, &completion) == REP_OK);
    /* A second post through the same reservation is refused. */
    assert(rep4_events_post_terminal(&queue, index, &completion) == REP_ERR_INVALID);
    rep_event_v4_t delivered = take();
    assert(delivered.kind == 4 && (delivered.flags & REP_EVENT_F_GUARANTEED) != 0);
    assert_empty();
    assert(rep4_events_post_terminal(&queue, index, &completion) == REP_ERR_INVALID);
    assert_empty();
    /* The wrong class, a free record and a long payload are refused. */
    assert(rep4_events_post_state(&queue, index, &completion) == REP_ERR_INVALID);
    rep4_events_release(&queue, index);
    assert(rep4_events_post_terminal(&queue, index, &completion) == REP_ERR_INVALID);
    uint32_t other = reserve(REP4_RECORD_TERMINAL);
    completion.payload_length = REP_EVENT_DATA_SIZE + 1U;
    assert(rep4_events_post_terminal(&queue, other, &completion) == REP_ERR_INVALID);
    assert(rep4_events_post_terminal(&queue, REP4_EVENT_RECORDS, &completion) == REP_ERR_INVALID);
    assert_empty();
}

static void test_state_coalescing(void)
{
    rep4_events_init(&queue);
    uint32_t index = reserve(REP4_RECORD_STATE);
    post_other(1, 10);
    rep_event_v4_t update = event(6, 0, 1);
    assert(rep4_events_post_state(&queue, index, &update) == REP_OK);
    post_other(1, 11);
    update = event(6, 0, 2);
    assert(rep4_events_post_state(&queue, index, &update) == REP_OK);
    post_other(1, 12);
    /* The coalesced record moves to its newest update's position. */
    rep_event_v4_t delivered = take();
    assert(delivered.kind == 1 && value_of(&delivered) == 10);
    delivered = take();
    assert(delivered.kind == 1 && value_of(&delivered) == 11);
    delivered = take();
    assert(delivered.kind == 6 && value_of(&delivered) == 2 && delivered.flags == REP_EVENT_F_COALESCED);
    delivered = take();
    assert(delivered.kind == 1 && value_of(&delivered) == 12);
    assert_empty();
    /* Delivered: the next update is not coalesced. */
    update = event(6, 0, 3);
    assert(rep4_events_post_state(&queue, index, &update) == REP_OK);
    delivered = take();
    assert(value_of(&delivered) == 3 && delivered.flags == 0);
    assert(queue.total_coalesced == 1);
    /* Release discards a pending update. */
    assert(rep4_events_post_state(&queue, index, &update) == REP_OK);
    rep4_events_release(&queue, index);
    assert_empty();
    assert(rep4_events_post_state(&queue, index, &update) == REP_ERR_INVALID);
}

static void test_reservation_limit(void)
{
    rep4_events_init(&queue);
    uint32_t indexes[REP4_EVENT_RECORDS];
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        indexes[i] = reserve(i % 2U == 0 ? REP4_RECORD_TERMINAL : REP4_RECORD_STATE);
    }
    uint32_t index = 0;
    assert(rep4_events_reserve(&queue, REP4_RECORD_STATE, &index) == REP_ERR_LIMIT);
    assert(rep4_events_reserve(&queue, (rep4_record_class_t)0, &index) == REP_ERR_INVALID);
    /* A delivered terminal record stays reserved until released. */
    rep_event_v4_t notice = event(2, 0, 0);
    assert(rep4_events_post_terminal(&queue, indexes[0], &notice) == REP_OK);
    (void)take();
    assert(rep4_events_reserve(&queue, REP4_RECORD_STATE, &index) == REP_ERR_LIMIT);
    rep4_events_release(&queue, indexes[0]);
    assert(reserve(REP4_RECORD_STATE) == indexes[0]);
}

static void test_suspend_resume(void)
{
    rep4_events_init(&queue);
    uint32_t terminal = reserve(REP4_RECORD_TERMINAL);
    uint32_t state = reserve(REP4_RECORD_STATE);
    uint32_t quiet = reserve(REP4_RECORD_STATE);
    post_other(1, 1);
    post_other(1, 2);
    rep_event_v4_t update = event(6, 0, 1);
    assert(rep4_events_post_state(&queue, state, &update) == REP_OK);
    rep4_events_suspend(&queue);
    /* Nothing is delivered while suspended; nothing is lost. */
    assert_empty();
    post_other(1, 3);
    update = event(6, 0, 2);
    assert(rep4_events_post_state(&queue, state, &update) == REP_OK);
    rep_event_v4_t notice = event(2, 0, 7);
    assert(rep4_events_post_terminal(&queue, terminal, &notice) == REP_OK);
    assert_empty();
    rep4_events_resume(&queue);
    for (uint32_t expected = 1; expected <= 3; expected++) {
        rep_event_v4_t delivered = take();
        assert(delivered.kind == 1 && value_of(&delivered) == expected);
        assert(delivered.flags == (REP_EVENT_F_GUARANTEED | REP_EVENT_F_GAP));
    }
    rep_event_v4_t delivered = take();
    assert(delivered.kind == 6 && value_of(&delivered) == 2);
    assert(delivered.flags == (REP_EVENT_F_COALESCED | REP_EVENT_F_GAP));
    delivered = take();
    assert(delivered.kind == 2 && delivered.flags == (REP_EVENT_F_GUARANTEED | REP_EVENT_F_GAP));
    assert_empty();
    /* Items posted after the resume carry no gap. */
    post_other(1, 4);
    update = event(6, 0, 3);
    assert(rep4_events_post_state(&queue, quiet, &update) == REP_OK);
    delivered = take();
    assert(value_of(&delivered) == 4 && delivered.flags == REP_EVENT_F_GUARANTEED && delivered.dropped == 0);
    delivered = take();
    assert(delivered.kind == 6 && delivered.flags == 0);
    assert_empty();
    /* Resume without suspend changes nothing. */
    rep4_events_resume(&queue);
    post_other(1, 6);
    delivered = take();
    assert(delivered.flags == REP_EVENT_F_GUARANTEED);
    /* An update coalesced after resume keeps the gap of the one it replaced. */
    update = event(6, 0, 4);
    assert(rep4_events_post_state(&queue, state, &update) == REP_OK);
    rep4_events_suspend(&queue);
    rep4_events_resume(&queue);
    update = event(6, 0, 5);
    assert(rep4_events_post_state(&queue, state, &update) == REP_OK);
    delivered = take();
    assert(value_of(&delivered) == 5);
    assert(delivered.flags == (REP_EVENT_F_COALESCED | REP_EVENT_F_GAP));
}

static void test_reset_at_stop(void)
{
    rep4_events_init(&queue);
    uint32_t index = reserve(REP4_RECORD_TERMINAL);
    rep_event_v4_t notice = event(2, 0, 0);
    assert(rep4_events_post_terminal(&queue, index, &notice) == REP_OK);
    post_other(1, 1);
    rep4_events_suspend(&queue);
    uint32_t sequence = queue.next_sequence;
    rep4_events_reset(&queue);
    assert(!queue.suspended && queue.next_sequence == sequence);
    assert_empty();
    assert(rep4_events_post_terminal(&queue, index, &notice) == REP_ERR_INVALID);
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        (void)reserve(REP4_RECORD_STATE);
    }
}

/* Delivery order across classes is production order, also when the
 * sequence counter wraps. */
static void test_order_across_wrap(void)
{
    rep4_events_init(&queue);
    queue.next_sequence = UINT32_MAX - 3U;
    uint32_t terminal = reserve(REP4_RECORD_TERMINAL);
    uint32_t state = reserve(REP4_RECORD_STATE);
    post_other(1, 0);
    rep_event_v4_t update = event(6, 0, 1);
    assert(rep4_events_post_state(&queue, state, &update) == REP_OK);
    post_other(1, 2);
    rep_event_v4_t notice = event(2, 0, 3);
    assert(rep4_events_post_terminal(&queue, terminal, &notice) == REP_OK);
    post_other(1, 4);
    post_other(1, 5);
    for (uint32_t expected = 0; expected <= 5; expected++) {
        rep_event_v4_t delivered = take();
        assert(value_of(&delivered) == expected);
    }
    assert_empty();
}

/* Section 9.3 liveness: three state sources posted round-robin while the
 * consumer takes only two items per round (an overloaded executor). Without
 * the bound the third record, re-sequenced by every coalesced post, would
 * never be delivered; with it, it waits at most REP4_EVENT_STATE_MAX_WAIT
 * deliveries and carries every coalesced update. */
static void test_state_starvation_bounded(void)
{
    rep4_events_init(&queue);
    uint32_t sources[3];
    uint32_t delivered_per_source[3] = {0, 0, 0};
    uint32_t updates[3] = {0, 0, 0};
    for (uint32_t i = 0; i < 3; i++) {
        sources[i] = reserve(REP4_RECORD_STATE);
    }
    uint32_t longest_wait = 0;
    uint32_t third_waited = 0; /* deliveries of others while the third is pending */
    bool third_pending = false;
    for (uint32_t round = 0; round < 40; round++) {
        for (uint32_t i = 0; i < 3; i++) {
            updates[i]++;
            rep_event_v4_t update = event(6, i + 1U, updates[i]);
            assert(rep4_events_post_state(&queue, sources[i], &update) == REP_OK);
        }
        third_pending = true;
        for (uint32_t taken = 0; taken < 2; taken++) {
            rep_event_v4_t delivered = take();
            uint32_t source = delivered.handle - 1U;
            assert(source < 3 && value_of(&delivered) == updates[source]); /* the newest state */
            delivered_per_source[source]++;
            if (source == 2) {
                third_pending = false;
                third_waited = 0;
            } else if (third_pending) {
                third_waited++;
            }
            if (third_waited > longest_wait) {
                longest_wait = third_waited;
            }
        }
    }
    assert(delivered_per_source[2] > 0);
    assert(longest_wait <= REP4_EVENT_STATE_MAX_WAIT);
    /* Without overload the newest-position rule is unchanged (see
     * test_state_coalescing), and a delivery resets the wait. */
    while (rep4_events_pending(&queue)) {
        (void)take();
    }
    assert_empty();
}

/* Of two aged records the one that waited longer goes first, whatever their
 * sequence numbers; a terminal record never ages ahead of the order. */
static void test_aged_order_and_terminal_records(void)
{
    rep4_events_init(&queue);
    uint32_t first = reserve(REP4_RECORD_STATE);
    uint32_t second = reserve(REP4_RECORD_STATE);
    rep_event_v4_t update = event(6, 1, 1);
    assert(rep4_events_post_state(&queue, first, &update) == REP_OK);
    update = event(6, 2, 2);
    assert(rep4_events_post_state(&queue, second, &update) == REP_OK);
    queue.deliveries = 20;
    queue.records[first].waiting_since = 10;  /* waited 10 */
    queue.records[second].waiting_since = 5;  /* waited 15, newer sequence */
    rep_event_v4_t delivered = take();
    assert(delivered.handle == 2);
    delivered = take();
    assert(delivered.handle == 1);
    assert_empty();

    rep4_events_init(&queue);
    uint32_t terminal = reserve(REP4_RECORD_TERMINAL);
    post_other(3, 30);
    rep_event_v4_t notice = event(7, 4, 40);
    assert(rep4_events_post_terminal(&queue, terminal, &notice) == REP_OK);
    queue.deliveries = 100; /* the terminal record's waiting_since is 0 */
    delivered = take();
    assert(delivered.kind == 1 && value_of(&delivered) == 30);
    delivered = take();
    assert(delivered.kind == 7);
    assert_empty();
}

/* Many state sources, each re-posted after every delivery, keep a record
 * aged at all times. Aged deliveries must not hold back terminal notices:
 * every second delivery follows sequence order. */
static void test_aged_records_do_not_starve_others(void)
{
    rep4_events_init(&queue);
    enum { SOURCES = 12 };
    uint32_t sources[SOURCES];
    for (uint32_t i = 0; i < SOURCES; i++) {
        sources[i] = reserve(REP4_RECORD_STATE);
        rep_event_v4_t update = event(6, i + 1U, 0);
        assert(rep4_events_post_state(&queue, sources[i], &update) == REP_OK);
    }
    uint32_t terminal = reserve(REP4_RECORD_TERMINAL);
    int terminal_at = -1;
    int other_at = -1;
    for (uint32_t delivery = 0; delivery < 1000; delivery++) {
        if (delivery == 100) {
            rep_event_v4_t notice = event(7, 99, 1);
            assert(rep4_events_post_terminal(&queue, terminal, &notice) == REP_OK);
            post_other(98, 2);
        }
        rep_event_v4_t delivered = take();
        if (delivered.kind == 7) {
            terminal_at = (int)delivery;
        }
        if (delivered.kind == 1) {
            other_at = (int)delivery;
        }
        for (uint32_t i = 0; i < SOURCES; i++) {
            rep_event_v4_t update = event(6, i + 1U, delivery);
            assert(rep4_events_post_state(&queue, sources[i], &update) == REP_OK);
        }
    }
    assert(terminal_at >= 100 && terminal_at <= 104);
    assert(other_at >= 100 && other_at <= 104);
}

/* Injected loss: a post with no record to land in is counted and survives the
 * reset at stop, so diagnostics can show it. */
static void test_lost_posts(void)
{
    rep4_event_queue_t queue;
    rep4_events_init(&queue);
    uint32_t terminal = 0;
    assert(rep4_events_reserve(&queue, REP4_RECORD_TERMINAL, &terminal) == REP_OK);
    rep_event_v4_t update = event(1, 0, 1);
    assert(rep4_events_post_terminal(&queue, terminal, &update) == REP_OK && queue.total_lost == 0);
    assert(rep4_events_post_terminal(&queue, terminal, &update) == REP_ERR_INVALID && queue.total_lost == 1);
    assert(rep4_events_post_state(&queue, REP4_EVENT_RECORDS - 1, &update) == REP_ERR_INVALID);
    assert(queue.total_lost == 2);
    rep4_events_reset(&queue);
    assert(queue.total_lost == 2);
}

int main(void)
{
    test_lost_posts();
    test_terminal_exactly_once();
    test_state_coalescing();
    test_reservation_limit();
    test_suspend_resume();
    test_reset_at_stop();
    test_order_across_wrap();
    test_state_starvation_bounded();
    test_aged_order_and_terminal_records();
    test_aged_records_do_not_starve_others();
    puts("rep4 events: OK");
    return 0;
}
