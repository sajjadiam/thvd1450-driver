/**
 * @file thvd1450_port.h
 * @brief MCU-independent GPIO and timebase contract.
 *
 * @details All operations execute in one serialized owner context and must be bounded and
 *     non-blocking. The core owns timing guards; the port owns physical pin access.
 */
#ifndef THVD1450_PORT_H
#define THVD1450_PORT_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Synchronous hardware operation result. */
typedef enum {
    THVD1450_PORT_OK = 0, /**< Requested operation established. */
    THVD1450_PORT_ERROR /**< Operation failed; output may be unknown. */
} thvd1450_port_status_t;

/** @brief Physical control operations; all mandatory unless explicitly stated otherwise. */
typedef struct {
    /**
     * @brief Establishes a non-driving RX pin configuration safely.
     * @param[in,out] context Board-owned hardware context.
     * @return Operation outcome.
     * @note Set inactive output latch before enabling GPIO output. For independent wiring,
     *     establish DE low before nRE low; for tied wiring establish DIR low.
     *     If DE is already inactive, preserve that condition throughout the entire operation.
     * @warning Board reset/boot bias and exclusive hardware allocation are integrator duties.
     *     Must remain callable for explicit recovery after a failed initialization or write.
     */
    thvd1450_port_status_t (*init_safe)(void *context);

    /**
     * @brief Writes the shared DE/nRE physical level.
     * @param[in,out] context Board-owned hardware context.
     * @param[in] high True drives DIR high; false drives DIR low.
     * @return Operation outcome.
     * @note Required for tied wiring only; one physical write, never two separate writes.
     */
    thvd1450_port_status_t (*set_dir)(void *context, bool high);

    /**
     * @brief Writes physical DE; high enables the driver.
     * @param[in,out] context Board-owned hardware context.
     * @param[in] high Requested physical level.
     * @return Operation outcome.
     * @note Required for independent and DE-only wiring.
     */
    thvd1450_port_status_t (*set_de)(void *context, bool high);

    /**
     * @brief Writes physical nRE; low enables the receiver.
     * @param[in,out] context Board-owned hardware context.
     * @param[in] high Requested physical level.
     * @return Operation outcome.
     * @note Required for independent wiring only.
     */
    thvd1450_port_status_t (*set_nre)(void *context, bool high);

    /**
     * @brief Attempts to release the bus regardless of previous software pin state.
     * @param[in,out] context Board-owned hardware context.
     * @return Operation outcome; failure means bus state is unknown.
     * @note Must be usable after a failed init_safe or GPIO write. Establish DIR low for tied
     *     wiring or DE low for independent/DE-only wiring; do not assert DE.
     * @warning No UART, timer wait or application callback is permitted here.
     */
    thvd1450_port_status_t (*force_release)(void *context);

    /**
     * @brief Reads a nominal 1 MHz free-running modulo-2^32 counter.
     * @param[in] context Board-owned hardware context.
     * @return Current raw counter value, in nominal microsecond ticks.
     * @note Counter must not stop, reset or change frequency during active operation.
     *     Sample after successful physical output writes; establish ordering in the port.
     */
    uint32_t (*get_time_us)(void *context);
} thvd1450_port_ops_t;

/**
 * @brief Port descriptor retained by reference for the instance lifetime.
 * @note Successful GPIO writes must establish or conservatively bound the pin transition
 *     before returning. A successful write is not external electrical readback.
 */
typedef struct {
    void *context; /**< Board-owned context; may be NULL if operations permit. */
    thvd1450_port_ops_t ops; /**< Immutable operation table. */
    uint32_t tick_max_hz; /**< Upper bound on actual counter frequency, >= nominal 1 MHz. */
} thvd1450_port_t;

#endif
