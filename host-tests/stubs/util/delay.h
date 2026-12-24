/*
 * Host-test stub for <util/delay.h>.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 */
#ifndef BRIDGE_HOST_STUB_UTIL_DELAY_H
#define BRIDGE_HOST_STUB_UTIL_DELAY_H

#include <stdint.h>
#include "../../avr_sim.h"

#define _delay_ms(ms) avr_sim_delay_ms((uint16_t)(ms))

#endif /* BRIDGE_HOST_STUB_UTIL_DELAY_H */
