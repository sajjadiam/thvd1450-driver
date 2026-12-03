/**
 * @file thvd1450_config.h
 * @brief Shared timing limits for the portable C11 transceiver core.
 *
 * @note Values are software policy, not measured system timing. See TI SLLSEY3E, section 7.8.
 */
#ifndef THVD1450_CONFIG_H
#define THVD1450_CONFIG_H

#include <stdint.h>

/** @brief Initial minimum driver-enable guard in microseconds. */
#define THVD1450_TX_ENABLE_MIN_US UINT32_C(10)
/** @brief Initial minimum receiver-enable guard in microseconds. */
#define THVD1450_RX_ENABLE_MIN_US UINT32_C(14)
/** @brief Initial software disable guard in microseconds. */
#define THVD1450_DISABLE_MIN_US UINT32_C(1)
/** @brief Initial post-UART-TC hold guard for the optional transport, in microseconds. */
#define THVD1450_TX_HOLD_MIN_US UINT32_C(1)
/** @brief Nominal microsecond counter frequency in hertz. */
#define THVD1450_TIMEBASE_NOMINAL_HZ UINT32_C(1000000)
/** @brief Maximum supported relative counter interval; includes quantization margin. */
#define THVD1450_INTERVAL_MAX_TICKS UINT32_C(0x7FFFFFFF)

#endif
