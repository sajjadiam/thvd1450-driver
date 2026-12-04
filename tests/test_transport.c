/* Host tests for transport ownership, final TC, deadlines and cleanup. */
#include "thvd1450_transport.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/** A deterministic peripheral simulation; no real IRQ concurrency is modeled. */
typedef struct {
    uint32_t now;
    bool de;
    bool nre;
    bool remote;
    bool quiescent;
    bool stuck_abort;
    bool fail_events;
    bool fail_release;
    bool fail_quiescence;
    bool fail_read;
    bool fail_remote;
    bool auto_de;
    bool fail_direction;
    bool direction_unstable;
    bool auto_sources_live;
    unsigned prepare_pending;
    unsigned start_busy;
    bool start_error;
    unsigned starts;
    unsigned releases;
    unsigned aborts;
    unsigned de_assertions;
    uint32_t id;
    thvd1450_control_t control;
    thvd1450_uart_events_t events;
    uint8_t rx_byte;
    bool rx_available;
} mock_t;

typedef struct {
    mock_t m;
    thvd1450_port_t gpio;
    thvd1450_uart_port_t uart;
    thvd1450_handle_t core;
    thvd1450_transport_handle_t transport;
    uint8_t data[3];
} fixture_t;

/* Start with an inactive driver and enabled receiver. */
static thvd1450_port_status_t mock_init(void *ctx)
{
    mock_t *m = ctx;
    m->de = false;
    m->nre = false;
    return THVD1450_PORT_OK;
}

/* A tied transition must be one physical operation. */
static thvd1450_port_status_t mock_dir(void *ctx, bool high)
{
    mock_t *m = ctx;
    m->de = high;
    m->nre = high;
    if (high) {
        assert(!m->remote);
        ++m->de_assertions;
    }
    return THVD1450_PORT_OK;
}

/* Separate DE must not alter nRE. */
static thvd1450_port_status_t mock_de(void *ctx, bool high)
{
    mock_t *m = ctx;
    m->de = high;
    if (high) {
        assert(!m->remote);
        ++m->de_assertions;
    }
    return THVD1450_PORT_OK;
}

/* Separate receiver control. */
static thvd1450_port_status_t mock_nre(void *ctx, bool high)
{
    ((mock_t *)ctx)->nre = high;
    return THVD1450_PORT_OK;
}

/* Emergency release is independent of the UART's abort status. */
static thvd1450_port_status_t mock_release(void *ctx)
{
    mock_t *m = ctx;
    ++m->releases;
    if (m->fail_release) {
        return THVD1450_PORT_ERROR;
    }
    m->de = false;
    if (m->control != THVD1450_CTRL_INDEPENDENT) {
        m->nre = false;
    }
    return THVD1450_PORT_OK;
}

/* Simulate the shared nominal microsecond counter. */
static uint32_t mock_now(void *ctx)
{
    return ((mock_t *)ctx)->now;
}

/* Preparation can be pending without starting data or enabling DE. */
static thvd1450_uart_status_t mock_prepare(void *ctx, uint32_t id)
{
    mock_t *m = ctx;
    assert(!m->de && !m->remote && id != 0U);
    if (m->prepare_pending != 0U) {
        --m->prepare_pending;
        return THVD1450_UART_PENDING;
    }
    m->id = id;
    m->events.tx_flags = 0U;
    return THVD1450_UART_OK;
}

/* A partial start failure may still leave DMA reading the buffer. */
static thvd1450_uart_status_t mock_start(void *ctx, const thvd1450_uart_tx_t *tx)
{
    mock_t *m = ctx;
    assert((m->auto_de ? !m->de : m->de) && !m->remote && tx->operation_id == m->id);
    assert(tx->data != NULL && tx->length == 3U);
    if (m->start_busy != 0U) {
        --m->start_busy;
        return THVD1450_UART_BUSY;
    }
    ++m->starts;
    if (m->auto_de) {
        m->de = true;
        m->nre = true;
        m->auto_sources_live = true;
    }
    m->quiescent = false;
    return m->start_error ? THVD1450_UART_ERROR : THVD1450_UART_OK;
}

/* Atomically consume the simulated mailbox. */
static thvd1450_uart_status_t mock_events(void *ctx, thvd1450_uart_events_t *events)
{
    mock_t *m = ctx;
    if (m->fail_events) {
        return THVD1450_UART_ERROR;
    }
    *events = m->events;
    m->events = (thvd1450_uart_events_t){0};
    return THVD1450_UART_OK;
}

/* External scheduler hint. */
static bool mock_has_events(void *ctx)
{
    const mock_t *m = ctx;
    return m->events.tx_flags != 0U || m->events.rx_flags != 0U;
}

/* Abort can remain pending indefinitely; the transport budget must bound it. */
static thvd1450_uart_status_t mock_abort(void *ctx, uint32_t id)
{
    mock_t *m = ctx;
    (void)id;
    ++m->aborts;
    if (m->auto_de && !m->fail_release) {
        m->de = false;
        m->nre = false;
        m->auto_sources_live = false;
    }
    if (m->stuck_abort) {
        return THVD1450_UART_PENDING;
    }
    m->quiescent = true;
    return THVD1450_UART_OK;
}

/* Only a positive quiescence observation releases ownership. */
static thvd1450_uart_status_t mock_quiescent(void *ctx, uint32_t id, bool *quiescent)
{
    mock_t *m = ctx;
    (void)id;
    if (m->fail_quiescence) {
        return THVD1450_UART_ERROR;
    }
    *quiescent = m->quiescent;
    return THVD1450_UART_OK;
}

/* Remote acceptance never opens while DE or nRE prevents valid remote RX. */
static thvd1450_uart_status_t mock_rx(void *ctx, thvd1450_uart_rx_policy_t policy)
{
    mock_t *m = ctx;
    if (policy == THVD1450_UART_RX_REMOTE) {
        assert(!m->de && !m->nre);
        if (m->fail_remote) {
            return THVD1450_UART_ERROR;
        }
        m->remote = true;
    } else {
        m->remote = false;
    }
    return THVD1450_UART_OK;
}

/* Optional ring mock: one already-accepted byte survives TX suppression. */
static thvd1450_uart_status_t mock_read(void *ctx, uint8_t *data, size_t capacity, size_t *count)
{
    mock_t *m = ctx;
    assert(capacity != 0U);
    if (m->fail_read) {
        return THVD1450_UART_ERROR;
    }
    *count = m->rx_available ? 1U : 0U;
    if (m->rx_available) {
        *data = m->rx_byte;
        m->rx_available = false;
    }
    return THVD1450_UART_OK;
}

/* Service the transport exactly once at the current simulated time. */
static void step(fixture_t *f)
{
    thvd1450_transport_process(&f->transport);
    ++f->m.now;
}

/* Observe lifecycle through the public snapshot. */
static thvd1450_transport_snapshot_t state(fixture_t *f)
{
    thvd1450_transport_snapshot_t s;
    assert(thvd1450_transport_get_state(&f->transport, &s) == THVD1450_TRANSPORT_OK);
    return s;
}

/* Consume the next terminal outcome before any coalesced RX activity. */
static thvd1450_transport_event_t terminal(fixture_t *f)
{
    for (unsigned i = 0U; i < 2048U && !f->transport.terminal_pending; ++i) {
        step(f);
    }
    thvd1450_transport_event_t e;
    assert(thvd1450_transport_take_event(&f->transport, &e) == THVD1450_TRANSPORT_OK);
    assert(e.type != THVD1450_TRANSPORT_EVENT_RX_ACTIVITY);
    return e;
}

/* Build fresh caller-owned storage with no dependence on the previous fixture. */
static void setup_core(fixture_t *f, thvd1450_control_t c, thvd1450_uart_backend_t b)
{
    memset(f, 0, sizeof *f);
    f->m.control = c;
    f->m.quiescent = true;
    f->m.now = UINT32_MAX - 20U;
    f->gpio = (thvd1450_port_t){
        .context = &f->m, .tick_max_hz = 1000000U,
        .ops = {mock_init, c == THVD1450_CTRL_TIED ? mock_dir : NULL,
            c != THVD1450_CTRL_TIED ? mock_de : NULL,
            c == THVD1450_CTRL_INDEPENDENT ? mock_nre : NULL, mock_release, mock_now}
    };
    f->uart = (thvd1450_uart_port_t){
        .context = &f->m, .backend = b, .max_tx_length = 3U, .max_rx_read = 8U,
        .ops = {mock_prepare, mock_start, mock_events, mock_has_events,
            mock_abort, mock_quiescent, mock_rx, mock_read}
    };
    const thvd1450_config_t cfg = {.control = c, .timing = {10U, 14U, 1U}};
    assert(thvd1450_init(&f->core, &cfg, &f->gpio) == THVD1450_OK);
    f->m.now += 15U;
    thvd1450_process(&f->core);
    thvd1450_event_t e;
    assert(thvd1450_take_event(&f->core, &e) == THVD1450_OK && e.type == THVD1450_EVENT_MODE_READY);
}

/* Bind a fully prepared core and consume the initial RX_READY record. */
static void setup(fixture_t *f, thvd1450_control_t c, thvd1450_uart_backend_t b)
{
    setup_core(f, c, b);
    const thvd1450_transport_binding_t binding = {&f->core, &f->gpio, &f->uart};
    const thvd1450_transport_config_t cfg = {
        c == THVD1450_CTRL_DE_ONLY ? THVD1450_MODE_TX_ECHO : THVD1450_MODE_TX, 1U, 100U
    };
    assert(thvd1450_transport_init(&f->transport, &cfg, &binding) == THVD1450_TRANSPORT_OK);
    thvd1450_transport_event_t e = terminal(f);
    assert(e.type == THVD1450_TRANSPORT_EVENT_RX_READY && e.rx_ready && f->m.remote);
}

/* Accept one immutable caller buffer. */
static void send(fixture_t *f, uint32_t timeout)
{
    const thvd1450_transport_tx_request_t req = {f->data, sizeof f->data, timeout};
    assert(thvd1450_transport_send(&f->transport, &req) == THVD1450_TRANSPORT_OK);
    assert(state(f).tx_buffer_owned);
    assert(thvd1450_transport_send(&f->transport, &req) == THVD1450_TRANSPORT_ERROR_BUSY);
}

/* Advance until exactly one hardware start has been accepted. */
static void wait_start(fixture_t *f)
{
    const unsigned before = f->m.starts;
    for (unsigned i = 0U; i < 128U && f->m.starts == before; ++i) {
        step(f);
    }
    assert(f->m.starts == before + 1U && f->m.de);
    assert(state(f).state == THVD1450_TRANSPORT_STATE_TX_ACTIVE);
}

/* Inject generation-tagged hardware events. */
static void tx_event(fixture_t *f, uint32_t id, uint32_t flags)
{
    f->m.events.tx_id = id;
    f->m.events.tx_flags = flags;
}

/* Verify all normal completion conditions before publishing a success. */
static void test_normal(thvd1450_control_t c, thvd1450_uart_backend_t backend)
{
    fixture_t f;
    setup(&f, c, backend);
    f.m.prepare_pending = 2U;
    f.m.start_busy = 2U;
    f.m.rx_available = true;
    f.m.rx_byte = 0x5AU;
    f.m.events.rx_flags = THVD1450_UART_RX_DATA | THVD1450_UART_RX_OVERFLOW;
    send(&f, 200U);
    wait_start(&f);
    uint8_t rx;
    size_t n;
    assert(thvd1450_transport_read(&f.transport, &rx, 1U, &n) == THVD1450_TRANSPORT_OK);
    assert(n == 1U && rx == 0x5AU && !f.m.remote);
    tx_event(&f, f.m.id, THVD1450_UART_TX_FEED_DONE);
    step(&f);
    tx_event(&f, f.m.id + 1U, THVD1450_UART_TX_WIRE_DONE);
    step(&f);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_TX_ACTIVE && f.m.de);
    tx_event(&f, f.m.id, THVD1450_UART_TX_WIRE_DONE);
    step(&f);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT);
    for (unsigned i = 0U; i < 5U; ++i) {
        step(&f);
    }
    assert(f.m.de && state(&f).tx_buffer_owned && f.m.starts == 1U);
    f.m.quiescent = true;
    thvd1450_transport_event_t e = terminal(&f);
    assert(e.type == THVD1450_TRANSPORT_EVENT_TX_RESULT && e.operation_id == f.m.id);
    assert(e.result == THVD1450_TRANSPORT_RESULT_SUCCESS && e.buffer_released);
    assert(e.rx_ready && e.bus_release_confirmed && !e.cleanup_failed && !f.m.de && f.m.remote);
    assert(thvd1450_transport_take_event(&f.transport, &e) == THVD1450_TRANSPORT_OK);
    assert(e.type == THVD1450_TRANSPORT_EVENT_RX_ACTIVITY && e.operation_id == 0U);
    assert(e.rx_flags == (THVD1450_UART_RX_DATA | THVD1450_UART_RX_OVERFLOW));
    assert(!e.buffer_released);
    assert(thvd1450_transport_take_event(&f.transport, &e) == THVD1450_TRANSPORT_ERROR_NO_DATA);
}

/* A minimum hold is measured after observing TC, even if quiescence is immediate. */
static void test_hold_and_deadline(void)
{
    fixture_t f;
    setup(&f, THVD1450_CTRL_TIED, THVD1450_UART_DMA);
    f.m.now = UINT32_MAX - 30U;
    send(&f, 100U);
    wait_start(&f);
    f.m.now = UINT32_MAX;
    f.m.quiescent = true;
    tx_event(&f, f.m.id, THVD1450_UART_TX_WIRE_DONE);
    thvd1450_transport_process(&f.transport);
    uint32_t deadline;
    assert(thvd1450_transport_next_deadline(&f.transport, &deadline) == THVD1450_TRANSPORT_OK);
    assert(deadline == 1U);
    f.m.now = 0U;
    thvd1450_transport_process(&f.transport);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT && f.m.de);
    f.m.now = 1U;
    thvd1450_transport_process(&f.transport);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_RX_RECOVERY && f.m.de);
    assert(terminal(&f).result == THVD1450_TRANSPORT_RESULT_SUCCESS);
}

/* Drive a transaction into a selected normal phase without completing it. */
static void reach(fixture_t *f, thvd1450_transport_state_t target)
{
    for (unsigned i = 0U; i < 128U && state(f).state != target; ++i) {
        if (state(f).state == THVD1450_TRANSPORT_STATE_TX_ACTIVE && f->m.starts != 0U) {
            f->m.quiescent = true;
            tx_event(f, f->m.id, THVD1450_UART_TX_WIRE_DONE);
        }
        step(f);
    }
    assert(state(f).state == target);
}

/* Timeout and explicit abort at each state prevent any later DE assertion. */
static void test_cancel_at(thvd1450_transport_state_t target, bool abort)
{
    fixture_t f;
    setup(&f, THVD1450_CTRL_INDEPENDENT, THVD1450_UART_INTERRUPT);
    send(&f, 200U);
    reach(&f, target);
    if (target == THVD1450_TRANSPORT_STATE_TX_ACTIVE) {
        wait_start(&f);
    } else if (target == THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT) {
        step(&f);
        step(&f);
        assert(f.m.de);
    }
    const unsigned de_count = f.m.de_assertions;
    if (abort) {
        assert(thvd1450_transport_abort(&f.transport) == THVD1450_TRANSPORT_OK);
        /* Simultaneous fatal+TC and expiry must not override explicit abort. */
        tx_event(&f, state(&f).operation_id, THVD1450_UART_TX_ERROR | THVD1450_UART_TX_WIRE_DONE);
    }
    f.m.now = f.transport.transaction_start_us + 200U;
    step(&f);
    assert(!f.m.de && f.m.releases == 1U && f.m.aborts != 0U);
    thvd1450_transport_event_t e = terminal(&f);
    assert(e.type == THVD1450_TRANSPORT_EVENT_TX_RESULT);
    assert(e.result == (abort ? THVD1450_TRANSPORT_RESULT_ABORTED : THVD1450_TRANSPORT_RESULT_TIMEOUT));
    assert(e.buffer_released && e.bus_release_confirmed && e.rx_ready && !e.cleanup_failed);
    assert(f.m.de_assertions == de_count);
}

/* Matching fatal error beats wire completion; a TC first observed at expiry loses. */
static void test_precedence(void)
{
    for (unsigned error = 0U; error < 2U; ++error) {
        fixture_t f;
        setup(&f, THVD1450_CTRL_TIED, THVD1450_UART_DMA);
        send(&f, 100U);
        wait_start(&f);
        tx_event(&f, f.m.id, THVD1450_UART_TX_WIRE_DONE |
            (error != 0U ? THVD1450_UART_TX_ERROR : 0U));
        f.m.now = f.transport.transaction_start_us + 100U;
        thvd1450_transport_event_t e = terminal(&f);
        assert(e.result == (error != 0U ? THVD1450_TRANSPORT_RESULT_ERROR :
            THVD1450_TRANSPORT_RESULT_TIMEOUT));
        assert(e.buffer_released && !e.cleanup_failed);
    }
}

/* Partial start errors and a stuck DMA must retain the buffer across FAULT. */
static void test_failed_cleanup(void)
{
    fixture_t f;
    setup(&f, THVD1450_CTRL_TIED, THVD1450_UART_DMA);
    f.m.start_error = true;
    f.m.stuck_abort = true;
    send(&f, 200U);
    const thvd1450_transport_event_t e = terminal(&f);
    assert(e.result == THVD1450_TRANSPORT_RESULT_ERROR && e.cleanup_failed);
    assert(!e.buffer_released && e.bus_release_confirmed && !e.rx_ready && !f.m.de);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_FAULT && state(&f).tx_buffer_owned);
    assert(thvd1450_transport_read(&f.transport, f.data, 1U, &(size_t){0}) ==
        THVD1450_TRANSPORT_ERROR_INVALID_STATE);
    assert(thvd1450_transport_recover(&f.transport) == THVD1450_TRANSPORT_OK);
    thvd1450_transport_event_t r = terminal(&f);
    assert(r.type == THVD1450_TRANSPORT_EVENT_RECOVERY_RESULT && r.cleanup_failed);
    assert(!r.buffer_released && r.operation_id == e.operation_id);
    f.m.stuck_abort = false;
    f.m.start_error = false;
    assert(thvd1450_transport_recover(&f.transport) == THVD1450_TRANSPORT_OK);
    r = terminal(&f);
    assert(r.result == THVD1450_TRANSPORT_RESULT_SUCCESS && r.buffer_released);
    assert(r.operation_id == e.operation_id && r.rx_ready && !r.cleanup_failed);
    assert(f.m.starts == 1U);
    send(&f, 200U);
    wait_start(&f);
    assert(f.m.id != e.operation_id);
    tx_event(&f, e.operation_id, THVD1450_UART_TX_WIRE_DONE);
    step(&f);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_TX_ACTIVE);
    assert(thvd1450_transport_abort(&f.transport) == THVD1450_TRANSPORT_OK);
    assert(terminal(&f).result == THVD1450_TRANSPORT_RESULT_ABORTED);
}

/* Binding and read errors must not mutate unaccepted transaction state. */
static void test_validation(void)
{
    fixture_t f;
    setup_core(&f, THVD1450_CTRL_TIED, THVD1450_UART_DMA);
    thvd1450_transport_binding_t b = {&f.core, &f.gpio, &f.uart};
    thvd1450_transport_config_t cfg = {THVD1450_MODE_TX_ECHO, 1U, 100U};
    assert(thvd1450_transport_init(&f.transport, &cfg, &b) == THVD1450_TRANSPORT_ERROR_UNSUPPORTED);
    cfg.tx_mode = THVD1450_MODE_TX;
    thvd1450_port_t wrong = f.gpio;
    b.clock_port = &wrong;
    assert(thvd1450_transport_init(&f.transport, &cfg, &b) == THVD1450_TRANSPORT_ERROR_INVALID_ARG);
    b.clock_port = &f.gpio;
    f.uart.ops.read_rx = NULL;
    assert(thvd1450_transport_init(&f.transport, &cfg, &b) == THVD1450_TRANSPORT_ERROR_INVALID_ARG);
    f.uart.max_rx_read = 0U;
    assert(thvd1450_transport_init(&f.transport, &cfg, &b) == THVD1450_TRANSPORT_OK);
    assert(terminal(&f).type == THVD1450_TRANSPORT_EVENT_RX_READY);
    assert(thvd1450_transport_read(&f.transport, f.data, 1U, &(size_t){0}) ==
        THVD1450_TRANSPORT_ERROR_UNSUPPORTED);
    const thvd1450_transport_tx_request_t req = {f.data, 4U, 100U};
    assert(thvd1450_transport_send(&f.transport, &req) == THVD1450_TRANSPORT_ERROR_INVALID_ARG);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_RX_IDLE && !f.m.de);
}

/* An event mailbox failure cannot yield a successful TX result. */
static void test_event_failure(void)
{
    fixture_t f;
    setup(&f, THVD1450_CTRL_TIED, THVD1450_UART_DMA);
    send(&f, 200U);
    wait_start(&f);
    f.m.fail_events = true;
    const thvd1450_transport_event_t e = terminal(&f);
    assert(e.result == THVD1450_TRANSPORT_RESULT_ERROR && e.cleanup_failed);
    assert(e.buffer_released && e.bus_release_confirmed && !e.rx_ready && !f.m.remote);
    f.m.fail_events = false;
    assert(thvd1450_transport_recover(&f.transport) == THVD1450_TRANSPORT_OK);
    assert(terminal(&f).result == THVD1450_TRANSPORT_RESULT_SUCCESS);
}

/* Minimal application binding: derive clock, omit hint and optional RX reader. */
static void test_minimal_binding(void)
{
    fixture_t f;
    setup_core(&f, THVD1450_CTRL_TIED, THVD1450_UART_DMA);
    f.uart.ops.has_events = NULL;
    f.uart.ops.read_rx = NULL;
    f.uart.max_rx_read = 0U;
    const thvd1450_transport_binding_t b = {.core = &f.core, .uart = &f.uart};
    const thvd1450_transport_config_t cfg = {THVD1450_MODE_TX, 1U, 100U};
    assert(thvd1450_transport_init(&f.transport, &cfg, &b) == THVD1450_TRANSPORT_OK);
    assert(terminal(&f).type == THVD1450_TRANSPORT_EVENT_RX_READY);
    assert(thvd1450_transport_has_pending(&f.transport));
    f.m.events.rx_flags = THVD1450_UART_RX_DATA;
    step(&f);
    thvd1450_transport_event_t e;
    assert(thvd1450_transport_take_event(&f.transport, &e) == THVD1450_TRANSPORT_OK);
    assert(e.type == THVD1450_TRANSPORT_EVENT_RX_ACTIVITY);
    send(&f, 200U);
    wait_start(&f);
    tx_event(&f, f.m.id, THVD1450_UART_TX_WIRE_DONE);
    f.m.quiescent = true;
    e = terminal(&f);
    assert(e.result == THVD1450_TRANSPORT_RESULT_SUCCESS && e.buffer_released && e.rx_ready);
    send(&f, 200U);
    wait_start(&f);
    assert(thvd1450_transport_abort(&f.transport) == THVD1450_TRANSPORT_OK);
    e = terminal(&f);
    assert(e.result == THVD1450_TRANSPORT_RESULT_ABORTED && e.buffer_released);
    assert(e.bus_release_confirmed && e.rx_ready && !f.m.de);
}

/* Two live transactions with equal generation IDs must remain isolated. */
static void test_transport_instances(void)
{
    fixture_t a;
    fixture_t b;
    setup(&a, THVD1450_CTRL_TIED, THVD1450_UART_DMA);
    setup(&b, THVD1450_CTRL_INDEPENDENT, THVD1450_UART_INTERRUPT);
    send(&a, 200U);
    send(&b, 200U);
    wait_start(&a);
    wait_start(&b);
    assert(a.m.id == b.m.id);
    tx_event(&a, a.m.id, THVD1450_UART_TX_WIRE_DONE);
    a.m.quiescent = true;
    const thvd1450_transport_event_t ea = terminal(&a);
    assert(ea.result == THVD1450_TRANSPORT_RESULT_SUCCESS && ea.buffer_released);
    assert(ea.rx_ready && !a.m.de);
    step(&b);
    assert(b.m.de && b.m.starts == 1U && state(&b).tx_buffer_owned);
    assert(state(&b).state == THVD1450_TRANSPORT_STATE_TX_ACTIVE);
    thvd1450_transport_event_t eb;
    assert(thvd1450_transport_take_event(&b.transport, &eb) ==
        THVD1450_TRANSPORT_ERROR_NO_DATA);
    assert(thvd1450_transport_abort(&b.transport) == THVD1450_TRANSPORT_OK);
    eb = terminal(&b);
    assert(eb.result == THVD1450_TRANSPORT_RESULT_ABORTED && eb.buffer_released);
    assert(eb.rx_ready && !b.m.de);
    assert(state(&a).state == THVD1450_TRANSPORT_STATE_RX_IDLE);
    assert(a.m.aborts == 0U && a.m.starts == 1U && a.m.remote);
    assert(thvd1450_transport_take_event(&a.transport, &eb) ==
        THVD1450_TRANSPORT_ERROR_NO_DATA);
}

/* Peripheral mock confirms stable inactive DIR, not the wire or DMA event. */
static thvd1450_uart_status_t mock_direction_idle(void *ctx, uint32_t id, bool *idle)
{
    const mock_t *m = ctx;
    (void)id;
    if (m->fail_direction) {
        return THVD1450_UART_ERROR;
    }
    *idle = !m->de && !m->auto_sources_live && !m->direction_unstable;
    return THVD1450_UART_OK;
}

/* Construct a hardware-only binding without initializing or using a GPIO core. */
static thvd1450_auto_de_port_t setup_auto_port(fixture_t *f)
{
    memset(f, 0, sizeof *f);
    f->m.auto_de = true;
    f->m.quiescent = true;
    f->m.now = UINT32_MAX - 5U;
    f->gpio = (thvd1450_port_t){
        .context = &f->m, .tick_max_hz = 1000000U, .ops.get_time_us = mock_now
    };
    f->uart = (thvd1450_uart_port_t){
        .context = &f->m, .backend = THVD1450_UART_DMA, .max_tx_length = 3U,
        .ops = {mock_prepare, mock_start, mock_events, NULL,
            mock_abort, mock_quiescent, mock_rx, NULL}
    };
    return (thvd1450_auto_de_port_t){
        .clock_port = &f->gpio, .uart = &f->uart,
        .assertion_min_ns = 10000U, .hold_min_ns = 1000U,
        .query_direction_idle = mock_direction_idle
    };
}

/* Verify explicit initialization and conservative guard quantization. */
static void setup_auto(fixture_t *f, thvd1450_auto_de_port_t *port)
{
    *port = setup_auto_port(f);
    const thvd1450_auto_de_config_t cfg = {
        .control = THVD1450_CTRL_TIED, .timing = {10U, 14U, 1U},
        .tx_hold_us = 1U, .cleanup_timeout_ticks = 100U
    };
    assert(thvd1450_transport_init_auto_de(&f->transport, &cfg, port) ==
        THVD1450_TRANSPORT_OK);
    assert(!state(f).bus_release_confirmed && !state(f).rx_ready);
    const uint32_t start = f->m.now;
    thvd1450_transport_process(&f->transport);
    f->m.now = start + 1U;
    thvd1450_transport_process(&f->transport);
    assert(!state(f).bus_release_confirmed);
    f->m.now = start + 2U;
    thvd1450_transport_process(&f->transport);
    assert(state(f).bus_release_confirmed && !f->m.remote);
    f->m.now = start + 14U;
    thvd1450_transport_process(&f->transport);
    assert(!f->m.remote);
    f->m.now = start + 15U;
    thvd1450_transport_process(&f->transport);
    assert(f->m.remote);
    assert(terminal(f).type == THVD1450_TRANSPORT_EVENT_RX_READY);
}

/* Release DIR independently of DMA ownership and only after matching final TC. */
static void test_auto_normal(void)
{
    fixture_t f;
    thvd1450_auto_de_port_t port;
    setup_auto(&f, &port);
    send(&f, 200U);
    wait_start(&f);
    tx_event(&f, f.m.id, THVD1450_UART_TX_FEED_DONE);
    step(&f);
    tx_event(&f, f.m.id + 1U, THVD1450_UART_TX_WIRE_DONE);
    step(&f);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_TX_ACTIVE);
    tx_event(&f, f.m.id, THVD1450_UART_TX_WIRE_DONE);
    step(&f);
    for (unsigned i = 0U; i < 5U; ++i) {
        step(&f);
    }
    assert(!state(&f).bus_release_confirmed && !f.m.remote);
    f.m.de = false;
    f.m.nre = false;
    f.m.auto_sources_live = false;
    const uint32_t start = f.m.now;
    thvd1450_transport_process(&f.transport);
    f.m.now = start + 2U;
    thvd1450_transport_process(&f.transport);
    assert(state(&f).bus_release_confirmed && state(&f).tx_buffer_owned);
    f.m.now = start + 15U;
    thvd1450_transport_process(&f.transport);
    assert(!f.m.remote && !f.transport.terminal_pending);
    uint32_t deadline;
    assert(thvd1450_transport_next_deadline(&f.transport, &deadline) ==
        THVD1450_TRANSPORT_OK);
    assert(deadline == f.transport.transaction_start_us + 200U);
    f.m.quiescent = true;
    const thvd1450_transport_event_t e = terminal(&f);
    assert(e.result == THVD1450_TRANSPORT_RESULT_SUCCESS && e.buffer_released);
    assert(e.bus_release_confirmed && e.rx_ready && f.m.releases == 0U);
}

/* A rejected capability does not claim a binding or touch hardware. */
static void test_auto_validation(void)
{
    fixture_t f;
    thvd1450_auto_de_port_t p = setup_auto_port(&f);
    thvd1450_auto_de_config_t cfg = {
        .control = THVD1450_CTRL_TIED, .timing = {10U, 14U, 1U},
        .tx_hold_us = 1U, .cleanup_timeout_ticks = 100U
    };
    p.assertion_min_ns = 9999U;
    assert(thvd1450_transport_init_auto_de(&f.transport, &cfg, &p) ==
        THVD1450_TRANSPORT_ERROR_UNSUPPORTED);
    p.assertion_min_ns = 10000U;
    p.hold_min_ns = 999U;
    assert(thvd1450_transport_init_auto_de(&f.transport, &cfg, &p) ==
        THVD1450_TRANSPORT_ERROR_UNSUPPORTED);
    p.hold_min_ns = 1000U;
    cfg.control = THVD1450_CTRL_INDEPENDENT;
    assert(thvd1450_transport_init_auto_de(&f.transport, &cfg, &p) ==
        THVD1450_TRANSPORT_ERROR_UNSUPPORTED);
    cfg.control = THVD1450_CTRL_TIED;
    p.query_direction_idle = NULL;
    assert(thvd1450_transport_init_auto_de(&f.transport, &cfg, &p) ==
        THVD1450_TRANSPORT_ERROR_INVALID_ARG);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_UNINITIALIZED);
    assert(f.m.starts == 0U && f.m.aborts == 0U && f.m.releases == 0U);
}

/* Failed release and failed buffer retirement are independent terminal evidence. */
static void test_auto_cleanup(bool release_failure)
{
    fixture_t f;
    thvd1450_auto_de_port_t port;
    setup_auto(&f, &port);
    send(&f, 200U);
    wait_start(&f);
    f.m.fail_release = release_failure;
    f.m.stuck_abort = !release_failure;
    assert(thvd1450_transport_abort(&f.transport) == THVD1450_TRANSPORT_OK);
    const thvd1450_transport_event_t e = terminal(&f);
    assert(e.result == THVD1450_TRANSPORT_RESULT_ABORTED && e.cleanup_failed);
    assert(e.buffer_released == release_failure);
    assert(e.bus_release_confirmed == !release_failure && !e.rx_ready);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_FAULT);
    f.m.fail_release = false;
    f.m.stuck_abort = false;
    assert(thvd1450_transport_recover(&f.transport) == THVD1450_TRANSPORT_OK);
    const thvd1450_transport_event_t recovered = terminal(&f);
    assert(recovered.result == THVD1450_TRANSPORT_RESULT_SUCCESS && recovered.buffer_released);
    assert(recovered.rx_ready && recovered.bus_release_confirmed && f.m.releases == 0U);
}

/* Cancel before any start, or let the active transaction time out. */
static void test_auto_cancel(bool timeout)
{
    fixture_t f;
    thvd1450_auto_de_port_t port;
    setup_auto(&f, &port);
    send(&f, 100U);
    if (timeout) {
        wait_start(&f);
    } else {
        assert(thvd1450_transport_abort(&f.transport) == THVD1450_TRANSPORT_OK);
    }
    const thvd1450_transport_event_t e = terminal(&f);
    assert(e.result == (timeout ? THVD1450_TRANSPORT_RESULT_TIMEOUT :
        THVD1450_TRANSPORT_RESULT_ABORTED));
    assert(e.buffer_released && e.bus_release_confirmed && e.rx_ready && !e.cleanup_failed);
    assert(f.m.starts == (timeout ? 1U : 0U) && f.m.releases == 0U);
}

/* Reach a chosen automatic phase with no GPIO core involvement. */
static void reach_auto(fixture_t *f, thvd1450_transport_state_t target)
{
    if (target == THVD1450_TRANSPORT_STATE_TX_PREPARE) {
        return;
    }
    wait_start(f);
    if (target == THVD1450_TRANSPORT_STATE_TX_ACTIVE) {
        return;
    }
    tx_event(f, f->m.id, THVD1450_UART_TX_WIRE_DONE);
    step(f);
    if (target == THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT) {
        return;
    }
    f->m.de = false;
    f->m.nre = false;
    f->m.auto_sources_live = false;
    f->m.quiescent = true;
    for (unsigned i = 0U; i < 32U && state(f).state != target; ++i) {
        step(f);
    }
    assert(state(f).state == target);
}

/* Check cancellation precedence at each reachable automatic normal state. */
static void test_auto_cancel_at(thvd1450_transport_state_t target, bool timeout)
{
    fixture_t f;
    thvd1450_auto_de_port_t p;
    setup_auto(&f, &p);
    send(&f, 200U);
    reach_auto(&f, target);
    const unsigned starts = f.m.starts;
    if (timeout) {
        f.m.now = f.transport.transaction_start_us + 200U;
    } else {
        assert(thvd1450_transport_abort(&f.transport) == THVD1450_TRANSPORT_OK);
        tx_event(&f, f.m.id, THVD1450_UART_TX_ERROR | THVD1450_UART_TX_WIRE_DONE);
    }
    const thvd1450_transport_event_t e = terminal(&f);
    assert(e.result == (timeout ? THVD1450_TRANSPORT_RESULT_TIMEOUT :
        THVD1450_TRANSPORT_RESULT_ABORTED));
    assert(e.buffer_released && e.bus_release_confirmed && e.rx_ready && !e.cleanup_failed);
    assert(f.m.starts == starts && f.m.releases == 0U && !f.m.de);
}

/* A low direction pin is insufficient until old TX producers are retired. */
static void test_auto_unretired_sources(void)
{
    fixture_t f;
    thvd1450_auto_de_port_t p;
    setup_auto(&f, &p);
    send(&f, 200U);
    wait_start(&f);
    f.m.de = false;
    f.m.nre = false;
    f.m.quiescent = true;
    tx_event(&f, f.m.id, THVD1450_UART_TX_WIRE_DONE);
    step(&f);
    for (unsigned i = 0U; i < 20U; ++i) {
        step(&f);
    }
    assert(!state(&f).bus_release_confirmed && !f.m.remote);
    assert(state(&f).state == THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT);
    f.m.auto_sources_live = false;
    assert(terminal(&f).result == THVD1450_TRANSPORT_RESULT_SUCCESS);
}

/* Invalidate prior idle evidence and repeat release if the port loses it. */
static void test_auto_lost_idle(void)
{
    fixture_t f;
    thvd1450_auto_de_port_t p;
    setup_auto(&f, &p);
    send(&f, 200U);
    wait_start(&f);
    assert(thvd1450_transport_abort(&f.transport) == THVD1450_TRANSPORT_OK);
    step(&f);
    assert(f.m.aborts == 1U);
    step(&f);
    f.m.fail_direction = true;
    step(&f);
    assert(!state(&f).bus_release_confirmed && !state(&f).rx_ready);
    step(&f);
    assert(f.m.aborts > 1U);
    const thvd1450_transport_event_t e = terminal(&f);
    assert(e.result == THVD1450_TRANSPORT_RESULT_ABORTED && e.cleanup_failed);
    assert(e.buffer_released && !e.bus_release_confirmed && !e.rx_ready);
    f.m.fail_direction = false;
    assert(thvd1450_transport_recover(&f.transport) == THVD1450_TRANSPORT_OK);
    assert(terminal(&f).result == THVD1450_TRANSPORT_RESULT_SUCCESS);
}

/* Partial start failure must run abort even when start never returned OK. */
static void test_auto_partial_start(void)
{
    fixture_t f;
    thvd1450_auto_de_port_t p;
    setup_auto(&f, &p);
    f.m.prepare_pending = 2U;
    f.m.start_busy = 2U;
    f.m.start_error = true;
    send(&f, 200U);
    const thvd1450_transport_event_t e = terminal(&f);
    assert(e.result == THVD1450_TRANSPORT_RESULT_ERROR && !e.cleanup_failed);
    assert(e.buffer_released && e.bus_release_confirmed && e.rx_ready);
    assert(f.m.starts == 1U && f.m.aborts != 0U && f.m.releases == 0U && !f.m.de);
}

/* Verify upper-bound clock conversion and both guard deadlines across rollover. */
static void test_auto_clock(void)
{
    fixture_t f;
    thvd1450_auto_de_port_t p = setup_auto_port(&f);
    f.gpio.tick_max_hz = 1100000U;
    thvd1450_auto_de_config_t cfg = {
        .control = THVD1450_CTRL_TIED, .timing = {10U, 14U, 1U},
        .tx_hold_us = 1U, .cleanup_timeout_ticks = 100U
    };
    assert(thvd1450_transport_init_auto_de(&f.transport, &cfg, &p) ==
        THVD1450_TRANSPORT_OK);
    const uint32_t start = f.m.now;
    thvd1450_transport_process(&f.transport);
    uint32_t deadline;
    assert(thvd1450_transport_next_deadline(&f.transport, &deadline) ==
        THVD1450_TRANSPORT_OK && deadline == start + 3U);
    f.m.now = start + 2U;
    thvd1450_transport_process(&f.transport);
    assert(!state(&f).bus_release_confirmed);
    f.m.now = start + 3U;
    thvd1450_transport_process(&f.transport);
    assert(state(&f).bus_release_confirmed && !f.m.remote);
    assert(thvd1450_transport_next_deadline(&f.transport, &deadline) ==
        THVD1450_TRANSPORT_OK && deadline == start + 17U);
    f.m.now = start + 16U;
    thvd1450_transport_process(&f.transport);
    assert(!f.m.remote);
    f.m.now = start + 17U;
    thvd1450_transport_process(&f.transport);
    assert(f.m.remote && terminal(&f).type == THVD1450_TRANSPORT_EVENT_RX_READY);
}

/* Software and automatic direction use independent contexts and generations. */
static void test_auto_mixed_instances(void)
{
    fixture_t sw;
    fixture_t hw;
    thvd1450_auto_de_port_t p;
    setup(&sw, THVD1450_CTRL_TIED, THVD1450_UART_INTERRUPT);
    setup_auto(&hw, &p);
    send(&sw, 200U);
    send(&hw, 200U);
    wait_start(&sw);
    wait_start(&hw);
    assert(sw.m.id == hw.m.id);
    assert(thvd1450_transport_abort(&hw.transport) == THVD1450_TRANSPORT_OK);
    const thvd1450_transport_event_t e = terminal(&hw);
    assert(e.result == THVD1450_TRANSPORT_RESULT_ABORTED && e.rx_ready);
    step(&sw);
    assert(sw.m.de && state(&sw).tx_buffer_owned && sw.m.aborts == 0U);
    tx_event(&sw, sw.m.id, THVD1450_UART_TX_WIRE_DONE);
    sw.m.quiescent = true;
    assert(terminal(&sw).result == THVD1450_TRANSPORT_RESULT_SUCCESS);
    assert(hw.m.releases == 0U && hw.m.remote && !hw.m.de);
}

/* TC at the exact transaction deadline is not a successful completion. */
static void test_auto_deadline_precedence(void)
{
    fixture_t f;
    thvd1450_auto_de_port_t p;
    setup_auto(&f, &p);
    send(&f, 200U);
    wait_start(&f);
    f.m.now = f.transport.transaction_start_us + 200U;
    tx_event(&f, f.m.id, THVD1450_UART_TX_WIRE_DONE);
    assert(terminal(&f).result == THVD1450_TRANSPORT_RESULT_TIMEOUT);
}

int main(void)
{
    for (unsigned c = 0U; c < 3U; ++c) {
        for (unsigned b = 0U; b < 3U; ++b) {
            test_normal((thvd1450_control_t)c, (thvd1450_uart_backend_t)b);
        }
    }
    static const thvd1450_transport_state_t states[] = {
        THVD1450_TRANSPORT_STATE_TX_PREPARE, THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT,
        THVD1450_TRANSPORT_STATE_TX_ACTIVE, THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT,
        THVD1450_TRANSPORT_STATE_RX_RECOVERY
    };
    for (size_t i = 0U; i < sizeof states / sizeof states[0]; ++i) {
        test_cancel_at(states[i], false);
        test_cancel_at(states[i], true);
    }
    test_hold_and_deadline();
    test_precedence();
    test_failed_cleanup();
    test_validation();
    test_event_failure();
    test_minimal_binding();
    test_transport_instances();
    test_auto_validation();
    test_auto_normal();
    test_auto_cleanup(true);
    test_auto_cleanup(false);
    test_auto_cancel(true);
    test_auto_cancel(false);
    static const thvd1450_transport_state_t auto_states[] = {
        THVD1450_TRANSPORT_STATE_TX_PREPARE, THVD1450_TRANSPORT_STATE_TX_ACTIVE,
        THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT, THVD1450_TRANSPORT_STATE_RX_RECOVERY
    };
    for (size_t i = 0U; i < sizeof auto_states / sizeof auto_states[0]; ++i) {
        test_auto_cancel_at(auto_states[i], false);
        test_auto_cancel_at(auto_states[i], true);
    }
    test_auto_unretired_sources();
    test_auto_lost_idle();
    test_auto_partial_start();
    test_auto_clock();
    test_auto_mixed_instances();
    test_auto_deadline_precedence();
    puts("transport tests passed: 9 backend/profile pairs, 10 cancellation/timeout paths, minimal binding, instance isolation");
    puts("hardware auto: initial tests, 8 cancellation paths and 6 extended scenarios passed");
    return 0;
}
