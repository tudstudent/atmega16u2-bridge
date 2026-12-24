/*
 * Host-test stub for <util/delay.h>.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 */
#ifndef MSP430PROG_HOST_STUB_UTIL_DELAY_H
#define MSP430PROG_HOST_STUB_UTIL_DELAY_H

#include <stdint.h>
#include "../../avr_sim.h"

#define _delay_ms(ms) avr_sim_delay_ms((uint16_t)(ms))

#endif /* MSP430PROG_HOST_STUB_UTIL_DELAY_H */
