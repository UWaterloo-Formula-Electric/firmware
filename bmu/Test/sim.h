#ifndef SIM_H
#define SIM_H
#include <stdbool.h>
#include <stdint.h>

/* Time and interrupts (simPort.c) */
uint64_t sim_now_us(void);
static inline uint32_t sim_ms(void) { return (uint32_t)(sim_now_us() / 1000); }
void sim_elapse_us(uint32_t us);
bool sim_in_isr(void);
bool sim_scheduler_running(void);
bool sim_interrupts_masked(void);

/* Every simulated millisecond, as an interrupt (simCar.c) */
void sim_ms_interrupts(void);
/* Now and then lets the next tick happen right here, to find races (simCar.c) */
void sim_maybe_preempt(void);

void sim_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#endif
