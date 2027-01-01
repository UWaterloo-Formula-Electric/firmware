/*
 * PC stand-ins for the STM32 HAL and FreeRTOS, so the whole VCU firmware can run on a PC (see vcuSimTest.c).
 * Not part of the firmware build. The headers in stubs/ all just include this one, the functions are in simRtos.c
 */
#ifndef SIM_STUBS_H_
#define SIM_STUBS_H_

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- CPU */
#define __weak      __attribute__((weak))
#define __unused    __attribute__((unused))
uint32_t __get_IPSR(void);
void simVcuDied(const char *reason);
#define NVIC_SystemReset()  simVcuDied("reset command")

typedef struct { uint32_t CSR; } RCC_TypeDef;
extern RCC_TypeDef simRcc;
#define RCC                             (&simRcc)
#define RCC_CSR_BORRSTF                 (1UL << 25)
#define RCC_CSR_PINRSTF                 (1UL << 26)
#define RCC_CSR_PORRSTF                 (1UL << 27)
#define RCC_CSR_SFTRSTF                 (1UL << 28)
#define RCC_CSR_IWDGRSTF                (1UL << 29)
#define RCC_CSR_WWDGRSTF                (1UL << 30)
#define RCC_CSR_LPWRRSTF                (1UL << 31)
#define RCC_FLAG_IWDGRST                RCC_CSR_IWDGRSTF
#define __HAL_RCC_GET_FLAG(flag)        ((simRcc.CSR & (flag)) != 0)
#define __HAL_RCC_CLEAR_RESET_FLAGS()   (simRcc.CSR = 0)

/* ---------------------------------------------------------------- HAL */
typedef enum { HAL_OK = 0, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
typedef enum { RESET = 0, SET = 1 } FlagStatus;
#define DISABLE 0
#define ENABLE  1

uint32_t HAL_GetTick(void);

typedef struct { uint16_t IDR, ODR; } GPIO_TypeDef;
extern GPIO_TypeDef simGpio[5];
#define GPIOA (&simGpio[0])
#define GPIOB (&simGpio[1])
#define GPIOC (&simGpio[2])
#define GPIOD (&simGpio[3])
#define GPIOE (&simGpio[4])
#define GPIO_PIN_0  ((uint16_t)(1U << 0))
#define GPIO_PIN_1  ((uint16_t)(1U << 1))
#define GPIO_PIN_2  ((uint16_t)(1U << 2))
#define GPIO_PIN_3  ((uint16_t)(1U << 3))
#define GPIO_PIN_4  ((uint16_t)(1U << 4))
#define GPIO_PIN_5  ((uint16_t)(1U << 5))
#define GPIO_PIN_6  ((uint16_t)(1U << 6))
#define GPIO_PIN_7  ((uint16_t)(1U << 7))
#define GPIO_PIN_8  ((uint16_t)(1U << 8))
#define GPIO_PIN_9  ((uint16_t)(1U << 9))
#define GPIO_PIN_10 ((uint16_t)(1U << 10))
#define GPIO_PIN_11 ((uint16_t)(1U << 11))
#define GPIO_PIN_12 ((uint16_t)(1U << 12))
#define GPIO_PIN_13 ((uint16_t)(1U << 13))
#define GPIO_PIN_14 ((uint16_t)(1U << 14))
#define GPIO_PIN_15 ((uint16_t)(1U << 15))
typedef enum { GPIO_PIN_RESET = 0, GPIO_PIN_SET } GPIO_PinState;
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin);
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state);
void HAL_GPIO_TogglePin(GPIO_TypeDef *port, uint16_t pin);

typedef struct { struct { uint32_t NbrOfConversion; } Init; } ADC_HandleTypeDef;
typedef struct { int unused; } TIM_HandleTypeDef;
typedef struct { int unused; } CAN_HandleTypeDef;
typedef struct { int unused; } IWDG_HandleTypeDef;
typedef struct { int unused; } I2C_HandleTypeDef;
typedef struct { int unused; } UART_HandleTypeDef;
extern ADC_HandleTypeDef hadc1;
extern TIM_HandleTypeDef htim1, htim3, htim6, htim7;
extern CAN_HandleTypeDef hcan3;
extern IWDG_HandleTypeDef hiwdg;
extern I2C_HandleTypeDef hi2c1;
extern UART_HandleTypeDef huart1, huart4;

HAL_StatusTypeDef HAL_ADC_Start_DMA(ADC_HandleTypeDef *hadc, uint32_t *buffer, uint32_t length);
void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc);
HAL_StatusTypeDef HAL_TIM_Base_Start(TIM_HandleTypeDef *htim);
#define __HAL_TIM_SET_PRESCALER(htim, prescaler)    ((void)(prescaler))
#define __HAL_TIM_GET_COUNTER(htim)                 0U
HAL_StatusTypeDef HAL_IWDG_Refresh(IWDG_HandleTypeDef *iwdg);

typedef struct { uint32_t APB1CLKDivider; } RCC_ClkInitTypeDef;
#define RCC_HCLK_DIV1 0U
#define HAL_RCC_GetClockConfig(config, latency) do { (config)->APB1CLKDivider = 4U; *(latency) = 0U; } while (0)
#define HAL_RCC_GetPCLK1Freq()                  50000000U

#define HAL_UART_Init(huart)                HAL_OK
#define HAL_UART_DeInit(huart)              HAL_OK
#define HAL_UART_Receive_DMA(huart, data, length)   HAL_OK
#define __HAL_UART_FLUSH_DRREGISTER(huart)  ((void)(huart))
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *huart, uint8_t *data, uint16_t length, uint32_t timeout);

#define I2C_MEMADD_SIZE_8BIT                1U
#define I2C_FLAG_BUSY                       1U
#define __HAL_I2C_GET_FLAG(hi2c, flag)      RESET
#define HAL_I2C_IsDeviceReady(hi2c, address, trials, timeout) HAL_OK
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *hi2c, uint16_t device, uint16_t address, uint16_t addressSize,
                                   uint8_t *data, uint16_t length, uint32_t timeout);
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *hi2c, uint16_t device, uint16_t address, uint16_t addressSize,
                                    uint8_t *data, uint16_t length, uint32_t timeout);

#define CAN_FILTERMODE_IDMASK   0U
#define CAN_FILTERSCALE_32BIT   1U
typedef struct {
    uint32_t FilterIdHigh, FilterIdLow, FilterMaskIdHigh, FilterMaskIdLow, FilterFIFOAssignment, FilterBank;
    uint32_t FilterMode, FilterScale, FilterActivation, SlaveStartFilterBank;
} CAN_FilterTypeDef;
HAL_StatusTypeDef HAL_CAN_ConfigFilter(CAN_HandleTypeDef *hcan, CAN_FilterTypeDef *filter);
uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *hcan);

/* ---------------------------------------------------------------- FreeRTOS */
typedef uint32_t TickType_t;
typedef long BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t StackType_t;
typedef struct { int unused; } StaticTask_t;
typedef struct SimTask *TaskHandle_t;
typedef struct SimQueue *QueueHandle_t;
typedef struct SimQueue *SemaphoreHandle_t;
typedef struct SimTimer *TimerHandle_t;
typedef TaskHandle_t xTaskHandle;
typedef QueueHandle_t xQueueHandle;
typedef void (*TimerCallbackFunction_t)(TimerHandle_t timer);

#define pdFALSE             ((BaseType_t)0)
#define pdTRUE              ((BaseType_t)1)
#define pdFAIL              pdFALSE
#define pdPASS              pdTRUE
#define portMAX_DELAY       ((TickType_t)0xFFFFFFFFUL)
#define configTICK_RATE_HZ  ((TickType_t)1000)
#define portTICK_PERIOD_MS  ((TickType_t)1)
#define configMINIMAL_STACK_SIZE        128
#define configTIMER_TASK_STACK_DEPTH    128
#define pdMS_TO_TICKS(ms)   ((TickType_t)(((TickType_t)(ms) * configTICK_RATE_HZ) / (TickType_t)1000))
#define configASSERT(x)     do { if (!(x)) simVcuDied("configASSERT"); } while (0)

#define portYIELD()                     do { } while (0)    // The simulation always runs the most urgent task next
#define portYIELD_FROM_ISR(woken)       ((void)(woken))
#define portDISABLE_INTERRUPTS()        do { } while (0)
#define portENABLE_INTERRUPTS()         do { } while (0)
#define taskDISABLE_INTERRUPTS()        do { } while (0)
#define taskENTER_CRITICAL()            simEnterCritical()
#define taskEXIT_CRITICAL()             simExitCritical()
#define taskENTER_CRITICAL_FROM_ISR()   (simEnterCritical(), 0UL)
#define taskEXIT_CRITICAL_FROM_ISR(mask) ((void)(mask), simExitCritical())
void simEnterCritical(void);
void simExitCritical(void);

#define taskSCHEDULER_NOT_STARTED   ((BaseType_t)1)
#define taskSCHEDULER_RUNNING       ((BaseType_t)2)
BaseType_t xTaskGetSchedulerState(void);
BaseType_t xPortIsInsideInterrupt(void);
TickType_t xTaskGetTickCount(void);
#define xTaskGetTickCountFromISR()  xTaskGetTickCount()
void vTaskDelay(TickType_t ticks);
void vTaskDelayUntil(TickType_t *lastWakeTime, TickType_t period);
#define vTaskList(buffer)               ((void)((buffer)[0] = '\0'))
#define vTaskGetRunTimeStats(buffer)    ((void)((buffer)[0] = '\0'))

typedef enum { eNoAction = 0, eSetBits, eIncrement } eNotifyAction;
BaseType_t xTaskNotify(TaskHandle_t task, uint32_t value, eNotifyAction action);
#define xTaskNotifyFromISR(task, value, action, woken)  ((void)(woken), xTaskNotify(task, value, action))
#define xTaskNotifyGive(task)                           xTaskNotify(task, 0, eIncrement)
BaseType_t xTaskNotifyWait(uint32_t clearOnEntry, uint32_t clearOnExit, uint32_t *value, TickType_t ticks);
uint32_t ulTaskNotifyTake(BaseType_t clearOnExit, TickType_t ticks);

#define pvPortMalloc(size)                  malloc(size)
#define vPortFree(memory)                   free(memory)
#define xPortGetFreeHeapSize()              0
#define xPortGetMinimumEverFreeHeapSize()   0

QueueHandle_t simQueueCreate(size_t length, size_t itemSize, size_t count);
BaseType_t simQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks, bool toFront);
BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks);
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t queue);
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t queue);
#define xQueueCreate(length, itemSize)              simQueueCreate(length, itemSize, 0)
#define xQueueSend(queue, item, ticks)              simQueueSend(queue, item, ticks, false)
#define xQueueSendToFront(queue, item, ticks)       simQueueSend(queue, item, ticks, true)
#define xQueueSendFromISR(queue, item, woken)       ((void)(woken), simQueueSend(queue, item, 0, false))
#define xQueueSendToFrontFromISR(queue, item, woken) ((void)(woken), simQueueSend(queue, item, 0, true))
#define xSemaphoreCreateMutex()                     simQueueCreate(1, 0, 1)
#define xSemaphoreCreateCounting(max, initial)      simQueueCreate(max, 0, initial)
#define xSemaphoreTake(semaphore, ticks)            xQueueReceive(semaphore, NULL, ticks)
#define xSemaphoreGive(semaphore)                   simQueueSend(semaphore, NULL, 0, false)

TimerHandle_t xTimerCreate(const char *name, TickType_t period, BaseType_t reload, void *id, TimerCallbackFunction_t cb);
BaseType_t xTimerStart(TimerHandle_t timer, TickType_t ticks);
BaseType_t xTimerStop(TimerHandle_t timer, TickType_t ticks);

/* ---------------------------------------------------------------- CMSIS-RTOS, used by freertos.c */
typedef enum {
    osPriorityIdle = -3, osPriorityLow, osPriorityBelowNormal, osPriorityNormal, osPriorityAboveNormal, osPriorityHigh,
    osPriorityRealtime
} osPriority;
typedef TaskHandle_t osThreadId;
typedef void (*SimTaskFunction_t)(const void *argument);
typedef struct { const char *name; SimTaskFunction_t function; osPriority priority; } osThreadDef_t;
#define osThreadDef(name, function, priority, instances, stack) \
    const osThreadDef_t os_thread_def_##name = { #name, (SimTaskFunction_t)(function), (priority) }
#define osThread(name)  &os_thread_def_##name
osThreadId osThreadCreate(const osThreadDef_t *definition, void *argument);
#define osDelay(ms)     vTaskDelay(ms)

/* ---------------------------------------------------------------- Prints */
// They go out over the simulated UART. A uint32_t is a long on the STM32 but not on a PC, so these also drop the l in %lu
int simPrintf(const char *format, ...);
int simSnprintf(char *buffer, size_t size, const char *format, ...);
int simSscanf(const char *text, const char *format, ...);
#ifdef SIM_FIRMWARE     // Set for the firmware's own files, see run.sh
#define printf simPrintf
#define snprintf simSnprintf
#define sscanf simSscanf
#define _write firmwareWrite
#endif

/* ---------------------------------------------------------------- For the test */
typedef struct { uint32_t id; uint8_t length; uint64_t data; } SimFrame_t;

extern uint32_t simAdc[16];         // What the ADC reads, in ADC_Indices_t order
extern uint8_t simEeprom[256];
extern bool simAdcStopped;
extern bool simCanDead;             // Nothing gets through (or nobody is there to acknowledge)
extern bool simRandomOrder;         // Interrupts and time slices land at random points instead of between tasks
extern const char *simDeathReason;  // Why the VCU stopped running, NULL while it runs
extern bool simVerbose;             // Print the VCU's debug output

void simStart(void);                            // vTaskStartScheduler
void simRun(uint32_t ms);
void simSendToVcu(uint32_t id, uint8_t length, uint64_t data);  // Queue a CAN frame from another node
void simNodesTick(void);                        // Implemented by the test: the other nodes, called every ms
void simNodesReceive(const SimFrame_t *frame);  // Implemented by the test: a frame from the VCU is on the bus

#endif /* SIM_STUBS_H_ */
