/*
 * Host-test stub for <avr/interrupt.h>.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * ISR(vector) becomes a plain host function avr_sim_<vector>() that the
 * test or avr_sim.c calls synchronously (interrupt concurrency is
 * bench-only).  cli()/sei() update the simulated SREG global interrupt bit
 * so the TX ISR trigger model can require interrupts to be enabled and
 * firmware critical sections can save/restore it.
 */
#ifndef BRIDGE_HOST_STUB_AVR_INTERRUPT_H
#define BRIDGE_HOST_STUB_AVR_INTERRUPT_H

#include "../../avr_sim.h"

#define ISR(vector) void avr_sim_##vector(void)
#define cli() do { avr_sim.sreg &= (uint8_t)~0x80u; } while (0)
#define sei() do { avr_sim.sreg |= 0x80u; } while (0)

#endif /* BRIDGE_HOST_STUB_AVR_INTERRUPT_H */
