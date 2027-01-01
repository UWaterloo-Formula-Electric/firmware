/* FreeRTOS port for the PC simulation. Each task is a ucontext, and time is simulated: it only moves on in sim_elapse_us */
#ifndef PORTMACRO_H
#define PORTMACRO_H
#include <stdint.h>

#define portCHAR       char
#define portFLOAT      float
#define portDOUBLE     double
#define portLONG       long
#define portSHORT      short
#define portSTACK_TYPE uint32_t
#define portBASE_TYPE  long

typedef portSTACK_TYPE StackType_t;
typedef long BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t TickType_t;
#define portMAX_DELAY           ((TickType_t)0xffffffffUL)
#define portTICK_TYPE_IS_ATOMIC 1

#define portSTACK_GROWTH   (-1)
#define portTICK_PERIOD_MS ((TickType_t)1000 / configTICK_RATE_HZ)
#define portBYTE_ALIGNMENT 8

void sim_yield(void);
void sim_enter_critical(void);
void sim_exit_critical(void);
uint32_t sim_raise_mask(void);
void sim_set_mask(uint32_t mask);
BaseType_t xPortIsInsideInterrupt(void);
void vPortValidateInterruptPriority(void);

#define portYIELD() sim_yield()
#define portEND_SWITCHING_ISR(x)                                                                                       \
    do {                                                                                                               \
        if ((x) != pdFALSE) {                                                                                          \
            portYIELD();                                                                                               \
        }                                                                                                              \
    } while (0)
#define portYIELD_FROM_ISR(x) portEND_SWITCHING_ISR(x)

#define portSET_INTERRUPT_MASK_FROM_ISR()    sim_raise_mask()
#define portCLEAR_INTERRUPT_MASK_FROM_ISR(x) sim_set_mask(x)
#define portDISABLE_INTERRUPTS()             ((void)sim_raise_mask())
#define portENABLE_INTERRUPTS()              sim_set_mask(0)
#define portENTER_CRITICAL()                 sim_enter_critical()
#define portEXIT_CRITICAL()                  sim_exit_critical()

#define portTASK_FUNCTION_PROTO(vFunction, pvParameters) void vFunction(void *pvParameters)
#define portTASK_FUNCTION(vFunction, pvParameters)       void vFunction(void *pvParameters)

#define portRECORD_READY_PRIORITY(p, r)  (r) |= (1UL << (p))
#define portRESET_READY_PRIORITY(p, r)   (r) &= ~(1UL << (p))
#define portGET_HIGHEST_PRIORITY(top, r) top = (31UL - (uint32_t)__builtin_clz((unsigned)(r)))

#define portASSERT_IF_INTERRUPT_PRIORITY_INVALID() vPortValidateInterruptPriority()
#define portNOP()
#define portINLINE           __inline
#define portFORCE_INLINE     inline __attribute__((always_inline))
#define portMEMORY_BARRIER() __asm volatile("" ::: "memory")
#endif
