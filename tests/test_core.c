/* Host verification of mode sequencing, timing, rejection and port failure. */
#include "thvd1450.h"
#include <assert.h>
#include <stdio.h>
#include <stddef.h>

/* The mock advances time during writes to test post-write timestamping. */
typedef struct {
    uint32_t now;
    unsigned writes;
    unsigned fail_at;
    unsigned releases;
    bool fail_release;
    bool de;
    bool nre;
    char trace[16];
    thvd1450_control_t control;
} mock_t;

/* Record an attempted physical edge; a failed write may have side effects. */
static thvd1450_port_status_t mock_write(mock_t *m, char code)
{
    assert(m->writes < sizeof m->trace);
    m->trace[m->writes++] = code;
    m->now += 3U;
    return m->writes == m->fail_at ? THVD1450_PORT_ERROR : THVD1450_PORT_OK;
}

/* Establish safe initial levels. */
static thvd1450_port_status_t mock_init(void *ctx)
{
    mock_t *m = ctx;
    m->de = false;
    m->nre = false;
    return mock_write(m, 'I');
}

/* Simulate a single tied GPIO. */
static thvd1450_port_status_t mock_dir(void *ctx, bool high)
{
    mock_t *m = ctx;
    m->de = high;
    m->nre = high;
    return mock_write(m, high ? 'T' : 'R');
}

/* Simulate independent DE. */
static thvd1450_port_status_t mock_de(void *ctx, bool high)
{
    mock_t *m = ctx;
    m->de = high;
    return mock_write(m, high ? 'D' : 'd');
}

/* Simulate independent nRE. */
static thvd1450_port_status_t mock_nre(void *ctx, bool high)
{
    mock_t *m = ctx;
    m->nre = high;
    return mock_write(m, high ? 'N' : 'n');
}

/* Simulate release, with independent nRE intentionally unspecified. */
static thvd1450_port_status_t mock_release(void *ctx)
{
    mock_t *m = ctx;
    ++m->releases;
    m->now += 3U;
    if (m->fail_release) {
        return THVD1450_PORT_ERROR;
    }
    m->de = false;
    if (m->control != THVD1450_CTRL_INDEPENDENT) {
        m->nre = false;
    }
    return THVD1450_PORT_OK;
}

/* Supply a deterministic wrapping clock. */
static uint32_t mock_now(void *ctx)
{
    return ((mock_t *)ctx)->now;
}

/* Expose only callbacks available in each physical wiring profile. */
static thvd1450_port_t make_port(mock_t *m, thvd1450_control_t control)
{
    m->control = control;
    return (thvd1450_port_t){
        .context = m,
        .ops = { mock_init, control == THVD1450_CTRL_TIED ? mock_dir : NULL,
            control != THVD1450_CTRL_TIED ? mock_de : NULL,
            control == THVD1450_CTRL_INDEPENDENT ? mock_nre : NULL,
            mock_release, mock_now },
        .tick_max_hz = 1000000U
    };
}

/* Start with the documented minimum timing policy. */
static thvd1450_config_t make_config(thvd1450_control_t control)
{
    return (thvd1450_config_t){ .control = control, .timing = {10U, 14U, 1U} };
}

/* Service a bounded transition, verifying every guard at threshold minus one. */
static thvd1450_event_t finish(thvd1450_handle_t *h, mock_t *m)
{
    for (unsigned i = 0; i < 8U && !h->event_pending; ++i) {
        uint32_t deadline = 0U;
        if (thvd1450_next_deadline(h, &deadline) == THVD1450_OK) {
            m->now = deadline - 1U;
            const unsigned writes = m->writes;
            assert(!thvd1450_has_pending(h));
            thvd1450_process(h);
            assert(m->writes == writes && !h->event_pending);
            m->now = deadline;
            assert(thvd1450_has_pending(h));
        }
        thvd1450_process(h);
    }
    thvd1450_event_t event;
    assert(thvd1450_has_pending(h));
    assert(thvd1450_take_event(h, &event) == THVD1450_OK);
    assert(thvd1450_take_event(h, &event) == THVD1450_ERROR_NO_DATA);
    assert(!thvd1450_has_pending(h));
    return event;
}

/* Assert mode outcome against the TI truth table, not internal step numbers. */
static void check_mode(thvd1450_handle_t *h, mock_t *m, thvd1450_mode_t mode)
{
    thvd1450_snapshot_t s;
    assert(thvd1450_get_state(h, &s) == THVD1450_OK);
    assert(s.state == THVD1450_STATE_READY && s.ready_valid && s.ready_mode == mode);
    assert(s.requested_mode == mode && s.pins.known);
    assert(m->de == (mode == THVD1450_MODE_TX || mode == THVD1450_MODE_TX_ECHO));
    assert(m->nre == (mode == THVD1450_MODE_TX || mode == THVD1450_MODE_STANDBY));
    assert(s.pins.de == m->de && s.pins.nre == m->nre);
    assert(s.release_confirmed == !m->de);
}

/* Map expected supported modes without using the driver's own predicate. */
static bool supported(thvd1450_control_t c, unsigned mode)
{
    static const unsigned masks[] = {3U, 15U, 5U};
    return (masks[c] & (1U << mode)) != 0U;
}

/* Exhaustively test all 24 directed supported pairs, including self-transitions. */
static void test_pairs(void)
{
    unsigned pairs = 0U;
    unsigned rejected = 0U;
    for (unsigned c = 0; c < 3U; ++c) {
        for (unsigned from = 0; from < 4U; ++from) {
            if (!supported((thvd1450_control_t)c, from)) {
                continue;
            }
            for (unsigned to = 0; to < 4U; ++to) {
                mock_t m = {.now = UINT32_MAX - 5U};
                thvd1450_handle_t h = {0};
                const thvd1450_port_t p = make_port(&m, (thvd1450_control_t)c);
                const thvd1450_config_t cfg = make_config((thvd1450_control_t)c);
                assert(thvd1450_init(&h, &cfg, &p) == THVD1450_OK);
                assert(h.guard_start_us == m.now && h.guard_ticks == 15U);
                assert(finish(&h, &m).type == THVD1450_EVENT_MODE_READY);
                assert(thvd1450_request_mode(&h, (thvd1450_mode_t)from) == THVD1450_OK);
                assert(finish(&h, &m).mode == (thvd1450_mode_t)from);
                check_mode(&h, &m, (thvd1450_mode_t)from);
                const unsigned writes = m.writes;
                const thvd1450_status_t result = thvd1450_request_mode(&h, (thvd1450_mode_t)to);
                if (!supported((thvd1450_control_t)c, to)) {
                    assert(result == THVD1450_ERROR_UNSUPPORTED && m.writes == writes);
                    check_mode(&h, &m, (thvd1450_mode_t)from);
                    ++rejected;
                    continue;
                }
                assert(result == THVD1450_OK);
                assert(thvd1450_request_mode(&h, (thvd1450_mode_t)to) == THVD1450_ERROR_BUSY);
                assert(finish(&h, &m).mode == (thvd1450_mode_t)to);
                check_mode(&h, &m, (thvd1450_mode_t)to);
                const unsigned expected = from == to ? 0U : c == 0U ? 1U :
                    (unsigned)((from == 0U && to == 1U) || (from == 1U && to == 0U) ||
                    (from == 2U && to == 3U) || (from == 3U && to == 2U)) + 1U;
                assert(m.writes - writes == expected);
                if (c == 1U && from == 0U && to == 1U) {
                    assert(m.trace[writes] == 'D' && m.trace[writes + 1U] == 'N');
                }
                if (c == 1U && from == 1U && to == 0U) {
                    assert(m.trace[writes] == 'n' && m.trace[writes + 1U] == 'd');
                }
                ++pairs;
            }
        }
    }
    assert(pairs == 24U && rejected == 8U);
    printf("mode pairs: %u; unsupported requests: %u\n", pairs, rejected);
}

/* Check fault release, deferred terminal record, explicit recovery and failure. */
static void test_faults(void)
{
    for (unsigned release_fail = 0; release_fail < 2U; ++release_fail) {
        mock_t m = {.fail_release = release_fail != 0U};
        thvd1450_handle_t h = {0};
        const thvd1450_port_t p = make_port(&m, THVD1450_CTRL_INDEPENDENT);
        const thvd1450_config_t cfg = make_config(THVD1450_CTRL_INDEPENDENT);
        assert(thvd1450_init(&h, &cfg, &p) == THVD1450_OK);
        (void)finish(&h, &m);
        m.fail_at = m.writes + 2U;
        assert(thvd1450_request_mode(&h, THVD1450_MODE_TX) == THVD1450_OK);
        thvd1450_event_t e = finish(&h, &m);
        assert(e.type == THVD1450_EVENT_FAULT && e.status == THVD1450_ERROR_PORT);
        assert(e.release_confirmed == !m.fail_release && m.releases == 1U);
        assert(h.snapshot.state == THVD1450_STATE_FAULT && !h.snapshot.ready_valid);
        assert(thvd1450_request_mode(&h, THVD1450_MODE_TX) == THVD1450_ERROR_INVALID_STATE);
        m.fail_at = 0U;
        assert(thvd1450_recover(&h) == THVD1450_OK);
        assert(finish(&h, &m).type == THVD1450_EVENT_MODE_READY);
        check_mode(&h, &m, THVD1450_MODE_RX);
    }
    mock_t m = {.fail_at = 1U};
    thvd1450_handle_t h = {0};
    const thvd1450_port_t p = make_port(&m, THVD1450_CTRL_TIED);
    const thvd1450_config_t cfg = make_config(THVD1450_CTRL_TIED);
    assert(thvd1450_init(&h, &cfg, &p) == THVD1450_ERROR_PORT);
    assert(thvd1450_recover(&h) == THVD1450_ERROR_BUSY);
    assert(finish(&h, &m).release_confirmed);
    assert(thvd1450_recover(&h) == THVD1450_OK);
    (void)finish(&h, &m);
    check_mode(&h, &m, THVD1450_MODE_RX);
}

/* Validate numeric limits, callback admission and clock tolerance. */
static void test_validation(void)
{
    mock_t m = {0};
    thvd1450_handle_t h = {0};
    thvd1450_port_t p = make_port(&m, THVD1450_CTRL_TIED);
    thvd1450_config_t cfg = make_config(THVD1450_CTRL_TIED);
    assert(thvd1450_init(NULL, &cfg, &p) == THVD1450_ERROR_INVALID_ARG);
    assert(thvd1450_request_mode(&h, THVD1450_MODE_RX) == THVD1450_ERROR_NOT_INITIALIZED);
    cfg.timing.tx_enable_us = 9U;
    assert(thvd1450_init(&h, &cfg, &p) == THVD1450_ERROR_INVALID_ARG);
    cfg.timing.tx_enable_us = UINT32_MAX;
    p.tick_max_hz = UINT32_MAX;
    assert(thvd1450_init(&h, &cfg, &p) == THVD1450_ERROR_INVALID_ARG);
    cfg = make_config(THVD1450_CTRL_TIED);
    p.tick_max_hz = 1000100U;
    p.ops.set_dir = NULL;
    assert(thvd1450_init(&h, &cfg, &p) == THVD1450_ERROR_INVALID_ARG);
    assert(m.writes == 0U && h.snapshot.state == THVD1450_STATE_UNINITIALIZED);
    p.ops.set_dir = mock_dir;
    assert(thvd1450_init(&h, &cfg, &p) == THVD1450_OK);
    assert(h.tx_enable_ticks == 12U && h.rx_enable_ticks == 16U && h.disable_ticks == 3U);
    assert(thvd1450_init(&h, &cfg, &p) == THVD1450_ERROR_INVALID_STATE);
    (void)finish(&h, &m);
    assert(thvd1450_request_mode(&h, (thvd1450_mode_t)99) == THVD1450_ERROR_INVALID_ARG);
    assert(thvd1450_request_mode(&h, THVD1450_MODE_RX) == THVD1450_OK);
    assert(thvd1450_request_mode(&h, THVD1450_MODE_TX) == THVD1450_ERROR_BUSY);
    (void)finish(&h, &m);
    assert(m.writes == 1U);
}

/* Exercise distinct contexts and clocks with interleaved operations. */
static void test_instances(void)
{
    mock_t a = {0}, b = {.now = 42U};
    thvd1450_handle_t x = {0}, y = {0};
    const thvd1450_port_t p = make_port(&a, THVD1450_CTRL_TIED);
    const thvd1450_port_t q = make_port(&b, THVD1450_CTRL_DE_ONLY);
    const thvd1450_config_t c = make_config(THVD1450_CTRL_TIED);
    const thvd1450_config_t d = make_config(THVD1450_CTRL_DE_ONLY);
    assert(thvd1450_init(&x, &c, &p) == THVD1450_OK);
    assert(thvd1450_init(&y, &d, &q) == THVD1450_OK);
    (void)finish(&x, &a);
    (void)finish(&y, &b);
    assert(thvd1450_request_mode(&x, THVD1450_MODE_TX) == THVD1450_OK);
    assert(thvd1450_request_mode(&y, THVD1450_MODE_TX_ECHO) == THVD1450_OK);
    (void)finish(&x, &a);
    assert(!b.de && y.snapshot.state == THVD1450_STATE_TRANSITIONING);
    (void)finish(&y, &b);
    check_mode(&x, &a, THVD1450_MODE_TX);
    check_mode(&y, &b, THVD1450_MODE_TX_ECHO);
}

/* Advance exactly one eligible owner step, including an expired guard if present. */
static void service_step(thvd1450_handle_t *h, mock_t *m)
{
    uint32_t deadline;
    if (thvd1450_next_deadline(h, &deadline) == THVD1450_OK) {
        m->now = deadline;
    }
    thvd1450_process(h);
}

/* Confirm immediate release, idempotency and separate disable/RX guards. */
static void check_abort(thvd1450_handle_t *h, mock_t *m)
{
    const unsigned writes = m->writes;
    const unsigned releases = m->releases;
    const bool nre = m->nre;
    thvd1450_time_t deadline;
    assert(thvd1450_abort_to_rx(h) == THVD1450_OK);
    assert(m->releases == releases + 1U && !m->de && m->writes == writes);
    assert(!h->snapshot.ready_valid && !h->snapshot.release_confirmed);
    assert(h->snapshot.requested_mode == THVD1450_MODE_RX);
    if (m->control == THVD1450_CTRL_INDEPENDENT) {
        assert(!h->snapshot.pins.known && m->nre == nre);
    }
    assert(thvd1450_next_deadline(h, &deadline) == THVD1450_OK);
    assert((uint32_t)(deadline - m->now) == 2U);
    assert(thvd1450_abort_to_rx(h) == THVD1450_OK && m->releases == releases + 1U);
    assert(thvd1450_request_mode(h, THVD1450_MODE_RX) == THVD1450_ERROR_BUSY);
    m->now = deadline - 1U;
    thvd1450_process(h);
    assert(m->writes == writes && !h->event_pending);
    m->now = deadline;
    thvd1450_process(h);
    assert(m->writes == writes + 1U && m->trace[writes] == 'I');
    assert(!m->de && !m->nre && h->snapshot.release_confirmed);
    assert(thvd1450_next_deadline(h, &deadline) == THVD1450_OK);
    assert((uint32_t)(deadline - m->now) == 15U);
    assert(thvd1450_abort_to_rx(h) == THVD1450_OK && m->releases == releases + 1U);
    const thvd1450_event_t e = finish(h, m);
    assert(e.type == THVD1450_EVENT_MODE_READY && e.mode == THVD1450_MODE_RX);
    assert(e.release_confirmed && e.status == THVD1450_OK);
    check_mode(h, m, THVD1450_MODE_RX);
}

/* Cancel every legal transition at all distinct pre-commit service boundaries. */
static unsigned test_abort_pair(thvd1450_control_t c, unsigned from, unsigned to)
{
    unsigned cuts = 0U;
    for (unsigned cut = 0U; cut < 4U; ++cut) {
        mock_t m = {.now = UINT32_MAX - 5U};
        thvd1450_handle_t h = {0};
        const thvd1450_port_t p = make_port(&m, c);
        const thvd1450_config_t cfg = make_config(c);
        assert(thvd1450_init(&h, &cfg, &p) == THVD1450_OK);
        (void)finish(&h, &m);
        assert(thvd1450_request_mode(&h, (thvd1450_mode_t)from) == THVD1450_OK);
        (void)finish(&h, &m);
        assert(thvd1450_request_mode(&h, (thvd1450_mode_t)to) == THVD1450_OK);
        for (unsigned i = 0U; i < cut && !h.event_pending; ++i) {
            service_step(&h, &m);
        }
        if (h.event_pending) {
            const unsigned releases = m.releases;
            assert(thvd1450_abort_to_rx(&h) == THVD1450_ERROR_BUSY);
            assert(m.releases == releases);
            (void)finish(&h, &m);
            check_abort(&h, &m);
            ++cuts;
            break;
        }
        check_abort(&h, &m);
        ++cuts;
    }
    return cuts;
}

/* Exercise cancellation in all wiring profiles, including initialization. */
static void test_abort_matrix(void)
{
    unsigned cuts = 0U;
    for (unsigned c = 0U; c < 3U; ++c) {
        mock_t m = {.now = UINT32_MAX - 5U};
        thvd1450_handle_t h = {0};
        const thvd1450_port_t p = make_port(&m, (thvd1450_control_t)c);
        const thvd1450_config_t cfg = make_config((thvd1450_control_t)c);
        assert(thvd1450_init(&h, &cfg, &p) == THVD1450_OK);
        check_abort(&h, &m);
        ++cuts;
        for (unsigned from = 0U; from < 4U; ++from) {
            for (unsigned to = 0U; to < 4U; ++to) {
                if (supported((thvd1450_control_t)c, from) &&
                    supported((thvd1450_control_t)c, to)) {
                    cuts += test_abort_pair((thvd1450_control_t)c, from, to);
                }
            }
        }
    }
    assert(cuts == 63U);
    printf("abort checkpoints: %u\n", cuts);
}

/* Test release failure, RX-restore failure and recovery without silent success. */
static void test_abort_failures(void)
{
    mock_t m = {0};
    thvd1450_handle_t h = {0};
    const thvd1450_port_t p = make_port(&m, THVD1450_CTRL_TIED);
    const thvd1450_config_t cfg = make_config(THVD1450_CTRL_TIED);
    assert(thvd1450_init(&h, &cfg, &p) == THVD1450_OK);
    (void)finish(&h, &m);
    assert(thvd1450_request_mode(&h, THVD1450_MODE_TX) == THVD1450_OK);
    service_step(&h, &m);
    m.fail_release = true;
    assert(thvd1450_abort_to_rx(&h) == THVD1450_ERROR_PORT);
    assert(m.releases == 1U && m.de && !h.snapshot.release_confirmed);
    assert(thvd1450_abort_to_rx(&h) == THVD1450_ERROR_BUSY);
    thvd1450_event_t e = finish(&h, &m);
    assert(e.type == THVD1450_EVENT_FAULT && !e.release_confirmed);
    assert(thvd1450_abort_to_rx(&h) == THVD1450_ERROR_INVALID_STATE);
    m.fail_release = false;
    assert(thvd1450_recover(&h) == THVD1450_OK);
    (void)finish(&h, &m);
    assert(thvd1450_request_mode(&h, THVD1450_MODE_TX) == THVD1450_OK);
    (void)finish(&h, &m);
    assert(thvd1450_abort_to_rx(&h) == THVD1450_OK);
    m.fail_at = m.writes + 1U;
    service_step(&h, &m);
    assert(h.snapshot.state == THVD1450_STATE_FAULT && m.releases == 3U);
    assert(!h.snapshot.release_confirmed && !h.snapshot.ready_valid);
    assert(thvd1450_recover(&h) == THVD1450_ERROR_BUSY);
    e = finish(&h, &m);
    assert(e.type == THVD1450_EVENT_FAULT && e.release_confirmed);
    assert(thvd1450_recover(&h) == THVD1450_OK);
    (void)finish(&h, &m);
    check_mode(&h, &m, THVD1450_MODE_RX);
}

/* Check the read-only binding query and event ownership without private-state access. */
static void test_binding_info(void)
{
    mock_t m = {0};
    thvd1450_handle_t h = {0};
    const thvd1450_port_t p = make_port(&m, THVD1450_CTRL_INDEPENDENT);
    const thvd1450_config_t cfg = make_config(THVD1450_CTRL_INDEPENDENT);
    thvd1450_binding_info_t info = {0};
    assert(thvd1450_abort_to_rx(NULL) == THVD1450_ERROR_INVALID_ARG);
    assert(thvd1450_abort_to_rx(&h) == THVD1450_ERROR_NOT_INITIALIZED);
    assert(thvd1450_get_binding_info(NULL, &info) == THVD1450_ERROR_INVALID_ARG);
    assert(thvd1450_get_binding_info(&h, NULL) == THVD1450_ERROR_INVALID_ARG);
    assert(thvd1450_get_binding_info(&h, &info) == THVD1450_ERROR_NOT_INITIALIZED);
    assert(thvd1450_init(&h, &cfg, &p) == THVD1450_OK);
    assert(thvd1450_get_binding_info(&h, &info) == THVD1450_OK);
    assert(info.port == &p && info.control == THVD1450_CTRL_INDEPENDENT && !info.event_pending);
    service_step(&h, &m);
    assert(thvd1450_get_binding_info(&h, &info) == THVD1450_OK && info.event_pending);
    (void)finish(&h, &m);
    assert(thvd1450_get_binding_info(&h, &info) == THVD1450_OK && !info.event_pending);
    assert(m.writes == 1U && m.releases == 0U);
}

int main(void)
{
    test_pairs();
    test_faults();
    test_validation();
    test_instances();
    test_abort_matrix();
    test_abort_failures();
    test_binding_info();
    puts("THVD1450 core tests passed");
    return 0;
}
