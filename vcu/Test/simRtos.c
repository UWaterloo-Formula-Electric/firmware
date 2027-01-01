/*
 * A simulated VCU board for the PC: FreeRTOS tasks, queues and timers on a virtual 1 ms clock, the CAN peripheral with
 * its 3 mailboxes and ID priority on a shared bus, the ADC, EEPROM, GPIO, debug UART and watchdog.
 * Not part of the firmware build, see vcuSimTest.c.
 *
 * Every task runs on its own stack until it waits for something. Code takes no time: the clock moves on once every task is
 * waiting. With simRandomOrder, the tick, CAN interrupts and equal priority tasks also get in at random FreeRTOS calls
 */
#define _XOPEN_SOURCE 700
#include <setjmp.h>
#include <stdarg.h>
#include <ucontext.h>

#include "simStubs.h"
#include "can.h"

int parseCANData(int id, void *data);   // Generated

struct SimTask {
    const char *name;
    int priority;
    SimTaskFunction_t function;
    void *argument;
    ucontext_t context;
    bool ready;
    bool hasTimeout;
    TickType_t wakeTick;
    const void *waitingFor;
    uint64_t readyOrder;
    uint32_t notifyValue;
    bool notified;
};

struct SimQueue {
    size_t length, itemSize, count;
    uint8_t *items;
};

struct SimTimer {
    TickType_t period, expireTick;
    bool active;
    TimerCallbackFunction_t callback;
};

#define MAX_TASKS 20
#define MAX_TIMERS 4
#define NUM_MAILBOXES 3
#define MAX_NODE_FRAMES 256
#define MAX_FILTERS 28
#define TASK_STACK_BYTES (256 * 1024)
#define FRAMES_PER_MS 4             // 500 kbit/s, ~130 bits per frame
#define UART_CHARS_PER_MS 23        // 230400 baud
#define ADC_SCAN_PERIOD_MS 10
#define IWDG_RESET_MS 14            // 13.6 to 20 ms, depending on the LSI

RCC_TypeDef simRcc;
GPIO_TypeDef simGpio[5] = { {0xFFFF, 0}, {0xFFFF, 0}, {0xFFFF, 0}, {0xFFFF, 0}, {0xFFFF, 0} };
ADC_HandleTypeDef hadc1 = { .Init.NbrOfConversion = 11 };
TIM_HandleTypeDef htim1, htim3, htim6, htim7;
CAN_HandleTypeDef hcan3;
IWDG_HandleTypeDef hiwdg;
I2C_HandleTypeDef hi2c1;
UART_HandleTypeDef huart1, huart4;

uint32_t simAdc[16];
uint8_t simEeprom[256];
bool simAdcStopped;
bool simCanDead;
bool simRandomOrder;
const char *simDeathReason;
bool simVerbose;

static ucontext_t schedulerContext;
static struct SimTask tasks[MAX_TASKS];
static int numTasks;
static struct SimTask *running;     // NULL while the scheduler (or the test) runs
static struct SimTimer timers[MAX_TIMERS];
static int numTimers;
static uint64_t order;
static TickType_t tick;
static bool started;
static bool inInterrupt;
static int criticalNesting;
static jmp_buf bootFailed;
static bool booting;

static uint32_t *adcBuffer;
static bool adcRunning;
static TickType_t lastIwdgRefresh;
static bool canStarted;
static CAN_FilterTypeDef filters[MAX_FILTERS];
static struct { bool full; SimFrame_t frame; } mailboxes[NUM_MAILBOXES];
static SimFrame_t nodeFrames[MAX_NODE_FRAMES];
static int numNodeFrames;

/*********************************************************************************************************************/
/*---------------------------------------------------Tasks-----------------------------------------------------------*/
/*********************************************************************************************************************/

static void busStep(void);
static void tickStep(void);

static void makeReady(struct SimTask *task)
{
    task->ready = true;
    task->hasTimeout = false;
    task->waitingFor = NULL;
    task->readyOrder = ++order;
}

static struct SimTask *mostUrgentTask(void)
{
    struct SimTask *best = NULL;
    for (int i = 0; i < numTasks; i++) {
        struct SimTask *t = &tasks[i];
        if (t->ready && (best == NULL || t->priority > best->priority
                         || (t->priority == best->priority && t->readyOrder < best->readyOrder))) {
            best = t;
        }
    }
    return best;
}

static void switchToScheduler(void)
{
    struct SimTask *self = running;
    running = NULL;
    swapcontext(&self->context, &schedulerContext);
}

static void runReadyTasks(void)
{
    struct SimTask *next;
    while (started && simDeathReason == NULL && (next = mostUrgentTask()) != NULL) {
        running = next;
        swapcontext(&schedulerContext, &next->context);
    }
}

void simVcuDied(const char *reason)
{
    if (simDeathReason == NULL) {
        simDeathReason = reason;
        if (simVerbose) printf("[%6lu] VCU died: %s\n", (unsigned long)tick, reason);
    }
    // A chip in reset lets go of its outputs and drops what it was going to send
    for (int i = 0; i < 5; i++) simGpio[i].ODR = 0;
    memset(mailboxes, 0, sizeof(mailboxes));

    if (running != NULL) {
        switchToScheduler();    // Never comes back, runReadyTasks stops once the VCU is dead
    } else if (booting) {
        longjmp(bootFailed, 1);
    }
}

// The running task waits for an object to change, or until the timeout
static void waitFor(const void *object, TickType_t ticks)
{
    if (running == NULL || inInterrupt || !started) {
        simVcuDied("waited where nothing can wait (before the scheduler runs, or in an interrupt)");
        return;
    }
    if (criticalNesting != 0) {
        simVcuDied("waited in a critical section");
    }
    running->ready = false;
    running->waitingFor = object;
    running->hasTimeout = (ticks != portMAX_DELAY);
    running->wakeTick = tick + ticks;
    switchToScheduler();
}

static void wakeWaiters(const void *object)
{
    for (int i = 0; i < numTasks; i++) {
        if (!tasks[i].ready && object != NULL && tasks[i].waitingFor == object) {
            makeReady(&tasks[i]);
        }
    }
}

// Called on every FreeRTOS call. Lets what is more urgent run first, as preemption does
static void preemptionPoint(void)
{
    if (running == NULL || inInterrupt || criticalNesting != 0 || !started) {
        return;
    }
    if (simRandomOrder && rand() % 16 == 0) {
        busStep();
    }
    if (simRandomOrder && rand() % 256 == 0) {
        tickStep();
    }
    struct SimTask *next = mostUrgentTask();
    const bool preempted = next != NULL && next->priority > running->priority;
    if (preempted || (simRandomOrder && rand() % 16 == 0)) {
        if (!preempted) {
            running->readyOrder = ++order;
        }
        switchToScheduler();
    }
}

static void taskEntry(void)
{
    running->function(running->argument);
    simVcuDied("a task returned");
}

osThreadId osThreadCreate(const osThreadDef_t *definition, void *argument)
{
    struct SimTask *task = &tasks[numTasks++];
    task->name = definition->name;
    task->priority = definition->priority;
    task->function = definition->function;
    task->argument = argument;
    getcontext(&task->context);
    task->context.uc_stack.ss_sp = malloc(TASK_STACK_BYTES);
    task->context.uc_stack.ss_size = TASK_STACK_BYTES;
    makecontext(&task->context, taskEntry, 0);
    makeReady(task);
    return task;
}

BaseType_t xTaskGetSchedulerState(void) { return started ? taskSCHEDULER_RUNNING : taskSCHEDULER_NOT_STARTED; }
BaseType_t xPortIsInsideInterrupt(void) { return inInterrupt; }
uint32_t __get_IPSR(void) { return inInterrupt ? 80 : 0; }
TickType_t xTaskGetTickCount(void) { return tick; }
uint32_t HAL_GetTick(void) { return tick; }

void simEnterCritical(void) { criticalNesting++; }
void simExitCritical(void)
{
    criticalNesting--;
    preemptionPoint();
}

void vTaskDelay(TickType_t ticks)
{
    if (ticks > 0) {
        waitFor(NULL, ticks);
    }
    preemptionPoint();
}

void vTaskDelayUntil(TickType_t *lastWakeTime, TickType_t period)
{
    const TickType_t wake = *lastWakeTime + period;
    *lastWakeTime = wake;
    if ((int32_t)(wake - tick) > 0) {
        waitFor(NULL, wake - tick);
    }
    preemptionPoint();
}

BaseType_t xTaskNotify(TaskHandle_t task, uint32_t value, eNotifyAction action)
{
    if (action == eSetBits) task->notifyValue |= value;
    if (action == eIncrement) task->notifyValue++;
    task->notified = true;
    wakeWaiters(task);
    preemptionPoint();
    return pdPASS;
}

BaseType_t xTaskNotifyWait(uint32_t clearOnEntry, uint32_t clearOnExit, uint32_t *value, TickType_t ticks)
{
    preemptionPoint();
    struct SimTask *self = running;
    if (!self->notified) {
        self->notifyValue &= ~clearOnEntry;
        if (ticks > 0) waitFor(self, ticks);
    }
    if (value != NULL) *value = self->notifyValue;
    if (!self->notified) return pdFALSE;
    self->notified = false;
    self->notifyValue &= ~clearOnExit;
    return pdTRUE;
}

uint32_t ulTaskNotifyTake(BaseType_t clearOnExit, TickType_t ticks)
{
    struct SimTask *self = running;
    if (self->notifyValue == 0 && ticks > 0) waitFor(self, ticks);
    const uint32_t value = self->notifyValue;
    if (value != 0) self->notifyValue = clearOnExit ? 0 : value - 1;
    self->notified = false;
    return value;
}

/*********************************************************************************************************************/
/*----------------------------------------------Queues and timers----------------------------------------------------*/
/*********************************************************************************************************************/

QueueHandle_t simQueueCreate(size_t length, size_t itemSize, size_t count)
{
    struct SimQueue *queue = calloc(1, sizeof(*queue));
    queue->length = length;
    queue->itemSize = itemSize;
    queue->count = count;
    queue->items = calloc(length + 1, itemSize + 1);
    return queue;
}

BaseType_t simQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks, bool toFront)
{
    preemptionPoint();
    const TickType_t start = tick;
    while (queue->count >= queue->length) {
        if (ticks == 0 || inInterrupt) return pdFALSE;
        if (ticks != portMAX_DELAY && tick - start >= ticks) return pdFALSE;
        waitFor(queue, ticks == portMAX_DELAY ? ticks : ticks - (tick - start));
    }
    if (item != NULL) {
        uint8_t *place = &queue->items[(toFront ? 0 : queue->count) * queue->itemSize];
        if (toFront) memmove(&queue->items[queue->itemSize], queue->items, queue->count * queue->itemSize);
        memcpy(place, item, queue->itemSize);
    }
    queue->count++;
    wakeWaiters(queue);
    preemptionPoint();
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks)
{
    preemptionPoint();
    const TickType_t start = tick;
    while (queue->count == 0) {
        if (ticks == 0 || inInterrupt) return pdFALSE;
        if (ticks != portMAX_DELAY && tick - start >= ticks) return pdFALSE;
        waitFor(queue, ticks == portMAX_DELAY ? ticks : ticks - (tick - start));
    }
    queue->count--;
    if (item != NULL) {
        memcpy(item, queue->items, queue->itemSize);
        memmove(queue->items, &queue->items[queue->itemSize], queue->count * queue->itemSize);
    }
    wakeWaiters(queue);
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t queue) { return queue->count; }
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t queue) { return queue->length - queue->count; }

TimerHandle_t xTimerCreate(const char *name, TickType_t period, BaseType_t reload, void *id, TimerCallbackFunction_t cb)
{
    (void)name; (void)reload; (void)id;
    struct SimTimer *timer = &timers[numTimers++];
    timer->period = period;
    timer->callback = cb;
    return timer;
}

BaseType_t xTimerStart(TimerHandle_t timer, TickType_t ticks)
{
    (void)ticks;
    timer->active = true;
    timer->expireTick = tick + timer->period;
    return pdPASS;
}

BaseType_t xTimerStop(TimerHandle_t timer, TickType_t ticks)
{
    (void)ticks;
    timer->active = false;
    return pdPASS;
}

/*********************************************************************************************************************/
/*-------------------------------------------------Hardware----------------------------------------------------------*/
/*********************************************************************************************************************/

GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin) { return (port->IDR & pin) ? GPIO_PIN_SET : GPIO_PIN_RESET; }
void HAL_GPIO_TogglePin(GPIO_TypeDef *port, uint16_t pin) { if (simDeathReason == NULL) port->ODR ^= pin; }
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{
    if (simDeathReason != NULL) return;
    if (state == GPIO_PIN_SET) port->ODR |= pin;
    else port->ODR &= (uint16_t)~pin;
}

HAL_StatusTypeDef HAL_ADC_Start_DMA(ADC_HandleTypeDef *hadc, uint32_t *buffer, uint32_t length)
{
    (void)hadc; (void)length;
    adcBuffer = buffer;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_TIM_Base_Start(TIM_HandleTypeDef *htim)
{
    if (htim == &htim6) adcRunning = true;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_IWDG_Refresh(IWDG_HandleTypeDef *iwdg)
{
    (void)iwdg;
    lastIwdgRefresh = tick;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *huart, uint8_t *data, uint16_t length, uint32_t timeout)
{
    (void)huart; (void)timeout;
    if (simVerbose && length > 0) {
        printf("[%6lu] %.*s%s", (unsigned long)tick, (int)length, (const char *)data, data[length - 1] == '\n' ? "" : "\n");
    }
    if (running != NULL && length > 0) {
        vTaskDelay((length + UART_CHARS_PER_MS - 1) / UART_CHARS_PER_MS);
    }
    return HAL_OK;
}

static const char *formatForPc(const char *format)
{
    static char converted[4][256];
    static int next;
    char *out = converted[next = (next + 1) % 4];
    size_t length = 0;
    for (bool inConversion = false; *format != '\0' && length < 255; format++) {
        if (*format == '%') inConversion = !inConversion;
        else if (inConversion && *format == 'l') continue;
        else if (inConversion && strchr("0123456789.+- #*hz", *format) == NULL) inConversion = false;
        out[length++] = *format;
    }
    out[length] = '\0';
    return out;
}

int simPrintf(const char *format, ...)
{
    char text[512];
    va_list arguments;
    va_start(arguments, format);
    const int length = vsnprintf(text, sizeof(text), formatForPc(format), arguments);
    va_end(arguments);
    HAL_UART_Transmit(&huart4, (uint8_t *)text, (uint16_t)strlen(text), 0);
    return length;
}

int simSnprintf(char *buffer, size_t size, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    const int length = vsnprintf(buffer, size, formatForPc(format), arguments);
    va_end(arguments);
    return length;
}

int simSscanf(const char *text, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    const int count = vsscanf(text, formatForPc(format), arguments);
    va_end(arguments);
    return count;
}

HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *hi2c, uint16_t device, uint16_t address, uint16_t addressSize,
                                   uint8_t *data, uint16_t length, uint32_t timeout)
{
    (void)hi2c; (void)device; (void)addressSize; (void)timeout;
    memcpy(data, &simEeprom[address], length);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *hi2c, uint16_t device, uint16_t address, uint16_t addressSize,
                                    uint8_t *data, uint16_t length, uint32_t timeout)
{
    (void)hi2c; (void)device; (void)addressSize; (void)timeout;
    memcpy(&simEeprom[address], data, length);
    return HAL_OK;
}

/*********************************************************************************************************************/
/*-----------------------------------------------------CAN-----------------------------------------------------------*/
/*********************************************************************************************************************/

HAL_StatusTypeDef HAL_CAN_ConfigFilter(CAN_HandleTypeDef *hcan, CAN_FilterTypeDef *filter)
{
    (void)hcan;
    filters[filter->FilterBank] = *filter;
    return HAL_OK;
}

static bool passesFilters(uint32_t id)
{
    const uint32_t reg = (id << 3) | 4U;    // As the filters see it: left aligned, with the extended ID bit
    for (int i = 0; i < MAX_FILTERS; i++) {
        const uint32_t want = (filters[i].FilterIdHigh << 16) | filters[i].FilterIdLow;
        const uint32_t mask = (filters[i].FilterMaskIdHigh << 16) | filters[i].FilterMaskIdLow;
        if (filters[i].FilterActivation == ENABLE && (reg & mask) == (want & mask)) return true;
    }
    return false;
}

// In place of common/f7/Src/userCanF7.c
void configCANFilters(CAN_HandleTypeDef *hcan);
int init_can_driver(void);
HAL_StatusTypeDef F7_canInit(CAN_HandleTypeDef *hcan)
{
    configCANFilters(hcan);
    return init_can_driver() == HAL_OK ? HAL_OK : HAL_ERROR;
}

HAL_StatusTypeDef F7_canStart(CAN_HandleTypeDef *hcan)
{
    (void)hcan;
    canStarted = true;
    return HAL_OK;
}

uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *hcan)
{
    (void)hcan;
    uint32_t level = 0;
    for (int i = 0; i < NUM_MAILBOXES; i++) level += !mailboxes[i].full;
    return level;
}

HAL_StatusTypeDef F7_sendCanMessage(int id, int length, uint8_t *data)
{
    for (int i = 0; i < NUM_MAILBOXES; i++) {
        if (!mailboxes[i].full) {
            SimFrame_t frame = { .id = (uint32_t)id, .length = (uint8_t)length };
            memcpy(&frame.data, data, (size_t)length);
            mailboxes[i].frame = frame;
            mailboxes[i].full = true;
            return HAL_OK;
        }
    }
    return HAL_ERROR;
}

void simSendToVcu(uint32_t id, uint8_t length, uint64_t data)
{
    if (numNodeFrames < MAX_NODE_FRAMES) {
        nodeFrames[numNodeFrames++] = (SimFrame_t){ id, length, data };
    }
}

// One frame on the bus: the lowest ID that anyone wants to send. Equal IDs in the VCU's mailboxes go by mailbox number, not
// by age, as on the real chip (TransmitFifoPriority is disabled)
static void busStep(void)
{
    int mailbox = -1, node = -1;

    if (simCanDead) return;
    for (int i = 0; canStarted && i < NUM_MAILBOXES; i++) {
        if (mailboxes[i].full && (mailbox < 0 || mailboxes[i].frame.id < mailboxes[mailbox].frame.id)) mailbox = i;
    }
    for (int i = 0; i < numNodeFrames; i++) {
        if (node < 0 || nodeFrames[i].id < nodeFrames[node].id) node = i;
    }

    if (mailbox >= 0 && (node < 0 || mailboxes[mailbox].frame.id < nodeFrames[node].id)) {
        const SimFrame_t frame = mailboxes[mailbox].frame;
        mailboxes[mailbox].full = false;
        simNodesReceive(&frame);
    } else if (node >= 0) {
        SimFrame_t frame = nodeFrames[node];
        memmove(&nodeFrames[node], &nodeFrames[node + 1], (size_t)(--numNodeFrames - node) * sizeof(nodeFrames[0]));
        if (simDeathReason == NULL && canStarted && passesFilters(frame.id)) {
            inInterrupt = true;
            parseCANData((int)frame.id, &frame.data);
            inInterrupt = false;
        }
    }
}

/*********************************************************************************************************************/
/*----------------------------------------------------Running--------------------------------------------------------*/
/*********************************************************************************************************************/

// As in main.c
void _handleError(char *file, int line);
void Error_Handler(void)
{
    _handleError("main.c", 0);
}

void userInit(void);
void printWDResetState(void);
void handleWatchdogReset(void);
void checkForWDReset(void);
void MX_FREERTOS_Init(void);

// What main() does from USER CODE 2 on
void simStart(void)
{
    lastIwdgRefresh = tick;
    booting = true;
    if (setjmp(bootFailed) == 0) {
        checkForWDReset();  // In HAL_MspInit
        userInit();
        printWDResetState();
#ifdef MAIN_HANDLES_WATCHDOG_RESET
        handleWatchdogReset();
#endif
        MX_FREERTOS_Init();
        started = true;
        criticalNesting = 0;
    }
    booting = false;
    runReadyTasks();
}

// The tick interrupt, with everything else that goes by time
static void tickStep(void)
{
    tick++;
    simNodesTick();
    if (simDeathReason != NULL || !started) return;

    if (tick - lastIwdgRefresh > IWDG_RESET_MS) {
        simVcuDied("the watchdog (IWDG) reset it");
        return;
    }
    if (adcRunning && !simAdcStopped && tick % ADC_SCAN_PERIOD_MS == 0) {
        memcpy(adcBuffer, simAdc, hadc1.Init.NbrOfConversion * sizeof(uint32_t));
        inInterrupt = true;
        HAL_ADC_ConvCpltCallback(&hadc1);
        inInterrupt = false;
    }
    for (int i = 0; i < numTimers; i++) {
        if (timers[i].active && (int32_t)(tick - timers[i].expireTick) >= 0) {
            timers[i].active = false;
            timers[i].callback(&timers[i]);
        }
    }
    for (int i = 0; i < numTasks; i++) {
        if (!tasks[i].ready && tasks[i].hasTimeout && (int32_t)(tick - tasks[i].wakeTick) >= 0) {
            makeReady(&tasks[i]);
        }
    }
}

void simRun(uint32_t ms)
{
    const TickType_t end = tick + ms;
    while ((int32_t)(end - tick) > 0) {
        tickStep();
        runReadyTasks();
        for (int i = 0; i < FRAMES_PER_MS; i++) {
            busStep();
            runReadyTasks();
        }
    }
}
