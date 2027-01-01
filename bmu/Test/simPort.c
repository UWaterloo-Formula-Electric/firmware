/* FreeRTOS port for the PC: every task runs on its own stack (ucontext), and time only moves on in sim_elapse_us */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include "FreeRTOS.h"
#include "task.h"
#include "sim.h"

#define HOST_STACK_BYTES (192 * 1024)

typedef struct {
    ucontext_t ctx;
    TaskFunction_t code;
    void *param;
} SimTask;

extern void *volatile pxCurrentTCB; // tasks.c

static ucontext_t mainCtx;
static bool schedulerRunning = false;
static uint32_t mask = 0; // BASEPRI
// Not 0, as in the ARM port: the first critical section leaves interrupts masked until the scheduler starts
static uint32_t criticalNesting = 0xaaaaaaaa;
static int isrDepth = 0;
static bool switchPending = false;
static uint64_t nowUs = 0;
static uint32_t ticksPending = 0;

uint64_t sim_now_us(void) { return nowUs; }
bool sim_in_isr(void) { return isrDepth > 0; }
bool sim_scheduler_running(void) { return schedulerRunning; }
bool sim_interrupts_masked(void) { return mask != 0; }

BaseType_t xPortIsInsideInterrupt(void) { return isrDepth > 0 ? pdTRUE : pdFALSE; }

// The real one asserts when the scheduler hasn't started yet, even outside of an interrupt (ulMaxPRIGROUPValue is 0)
void vPortValidateInterruptPriority(void) { configASSERT(schedulerRunning); }

static SimTask *currentTask(void) { return *(SimTask **)(*(StackType_t **)pxCurrentTCB); }

static void taskEntry(void)
{
    SimTask *t = currentTask();
    sim_set_mask(0);
    t->code(t->param);
    sim_fail("a task function returned");
}

StackType_t *pxPortInitialiseStack(StackType_t *top, TaskFunction_t code, void *param)
{
    SimTask *t = calloc(1, sizeof(*t));
    t->code = code;
    t->param = param;
    getcontext(&t->ctx);
    t->ctx.uc_stack.ss_sp = malloc(HOST_STACK_BYTES);
    t->ctx.uc_stack.ss_size = HOST_STACK_BYTES;
    t->ctx.uc_link = NULL;
    makecontext(&t->ctx, taskEntry, 0);
    top--;
    *top = (StackType_t)(uintptr_t)t;
    return top;
}

static void doSwitch(void)
{
    switchPending = false;
    SimTask *old = currentTask();
    vTaskSwitchContext();
    SimTask *new = currentTask();
    if (new != old) {
        swapcontext(&old->ctx, &new->ctx);
    }
}

static void runPending(void)
{
    // Like the tail of an interrupt: anything held up runs now, then PendSV
    while (schedulerRunning && isrDepth == 0 && mask == 0 && (ticksPending > 0 || switchPending)) {
        if (ticksPending > 0) {
            ticksPending = 0; // The SysTick can only be pending once, more than one is lost
            isrDepth++;
            sim_ms_interrupts();
            const uint32_t saved = sim_raise_mask();
            if (xTaskIncrementTick() != pdFALSE) {
                switchPending = true;
            }
            sim_set_mask(saved);
            isrDepth--;
            continue;
        }
        doSwitch();
    }
}

void sim_yield(void)
{
    switchPending = true;
    runPending();
}

uint32_t sim_raise_mask(void)
{
    const uint32_t old = mask;
    mask = 1;
    return old;
}

void sim_set_mask(uint32_t m)
{
    mask = m;
    runPending();
}

void sim_enter_critical(void)
{
    mask = 1;
    criticalNesting++;
    if (criticalNesting == 1) {
        configASSERT(isrDepth == 0); // As in the ARM port
    }
}

void sim_exit_critical(void)
{
    configASSERT(criticalNesting);
    criticalNesting--;
    if (criticalNesting == 0) {
        sim_set_mask(0);
        sim_maybe_preempt();
    }
}

void sim_elapse_us(uint32_t us)
{
    if (isrDepth > 0) {
        nowUs += us; // Time in interrupts counts, but nothing can interrupt it here
        return;
    }
    while (us > 0) {
        const uint32_t toTick = 1000 - (uint32_t)(nowUs % 1000);
        const uint32_t step = us < toTick ? us : toTick;
        nowUs += step;
        us -= step;
        if (step == toTick) {
            if (schedulerRunning) {
                ticksPending++;
                runPending();
            } else {
                isrDepth++;
                sim_ms_interrupts();
                isrDepth--;
            }
        }
    }
}

BaseType_t xPortStartScheduler(void)
{
    criticalNesting = 0;
    schedulerRunning = true;
    ticksPending = 0;
    mask = 0;
    swapcontext(&mainCtx, &currentTask()->ctx);
    return pdFALSE;
}

void vPortEndScheduler(void) { sim_fail("vPortEndScheduler"); }

void vApplicationIdleHook(void)
{
    sim_elapse_us(1000 - (uint32_t)(nowUs % 1000)); // Nothing to do until the next tick
}

void xPortSysTickHandler(void) {}

/* cmsis_os.c and freertos code that call the port functions by name */
void vPortEnterCritical(void) { sim_enter_critical(); }
void vPortExitCritical(void) { sim_exit_critical(); }
