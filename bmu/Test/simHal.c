/* The STM32 HAL functions that the BMU uses, on simulated hardware */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "FreeRTOS.h"
#include "task.h"
#include "adc.h"
#include "can.h"
#include "dma.h"
#include "gpio.h"
#include "iwdg.h"
#include "spi.h"
#include "tim.h"
#include "usart.h"
#include "sim.h"
#include "simCar.h"

ADC_HandleTypeDef hadc1, hadc2;
IWDG_HandleTypeDef hiwdg;
SPI_HandleTypeDef hspi4;
TIM_HandleTypeDef htim1, htim2, htim3, htim4, htim5, htim6, htim7, htim8, htim9, htim12;
UART_HandleTypeDef huart2, huart5;
uint32_t SystemCoreClock = 200000000;

bool hw_can_dead = false;
uint32_t hw_reset_flags = 0;
bool hw_verbose = false;
bool hw_echo_uart = false;
int hw_preempt_one_in = 0;
uint64_t hw_last_iwdg_us = 0;
uint32_t hw_iwdg_max_gap_us = 0;
int hw_software_resets = 0;

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *init)
{
    (void)port;
    (void)init;
}
void MX_DMA_Init(void) {}
void MX_ADC1_Init(void) { hadc1.Instance = ADC1; }
void MX_ADC2_Init(void) { hadc2.Instance = ADC2; }
HAL_StatusTypeDef HAL_CAN_Init(CAN_HandleTypeDef *h)
{
    h->State = HAL_CAN_STATE_READY;
    return HAL_OK;
}
void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t p, uint32_t sub)
{
    (void)irq;
    (void)p;
    (void)sub;
}
void HAL_NVIC_EnableIRQ(IRQn_Type irq) { (void)irq; }
void HAL_NVIC_DisableIRQ(IRQn_Type irq) { (void)irq; }
void HAL_GPIO_DeInit(GPIO_TypeDef *port, uint32_t pin)
{
    (void)port;
    (void)pin;
}
void MX_SPI4_Init(void) { hspi4.Instance = SPI4; }
void MX_IWDG_Init(void)
{
    hiwdg.Instance = IWDG;
    hw_last_iwdg_us = sim_now_us();
}
void MX_TIM1_Init(void) { htim1.Instance = TIM1; }
void MX_TIM2_Init(void) { htim2.Instance = TIM2; }
void MX_TIM3_Init(void) { htim3.Instance = TIM3; }
void MX_TIM4_Init(void) { htim4.Instance = TIM4; }
void MX_TIM5_Init(void) { htim5.Instance = TIM5; }
void MX_TIM6_Init(void) { htim6.Instance = TIM6; }
void MX_TIM7_Init(void) { htim7.Instance = TIM7; }
void MX_TIM8_Init(void) { htim8.Instance = TIM8; }
void MX_TIM9_Init(void) { htim9.Instance = (TIM_TypeDef *)TIM9_BASE; }
void MX_TIM12_Init(void) { htim12.Instance = TIM12; }
void MX_USART2_UART_Init(void) { huart2.Instance = USART2; }
void MX_UART5_Init(void) { huart5.Instance = UART5; }

HAL_StatusTypeDef HAL_Init(void) { return HAL_OK; }
HAL_StatusTypeDef HAL_RCC_OscConfig(RCC_OscInitTypeDef *x)
{
    (void)x;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_RCC_ClockConfig(RCC_ClkInitTypeDef *x, uint32_t l)
{
    (void)x;
    (void)l;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_PWREx_EnableOverDrive(void) { return HAL_OK; }
void HAL_RCC_GetClockConfig(RCC_ClkInitTypeDef *c, uint32_t *l)
{
    memset(c, 0, sizeof(*c));
    c->APB1CLKDivider = RCC_HCLK_DIV4;
    *l = 6;
}
uint32_t HAL_RCC_GetPCLK1Freq(void) { return 50000000; }
uint32_t HAL_GetTick(void) { return sim_ms(); }
void HAL_Delay(uint32_t ms) { sim_elapse_us(ms * 1000); }
void sim_system_reset(void)
{
    hw_software_resets++;
    sim_fail("software reset");
}
uint32_t sim_get_ipsr(void) { return sim_in_isr() ? 15 : 0; }

/* ---- GPIO ---- */
bool hw_output(GPIO_TypeDef *port, uint16_t pin) { return (port->ODR & pin) != 0; }
void hw_set_input(GPIO_TypeDef *port, uint16_t pin, bool high)
{
    if (high) {
        port->IDR |= pin;
    } else {
        port->IDR &= ~(uint32_t)pin;
    }
}
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{
    return (port->IDR & pin) ? GPIO_PIN_SET : GPIO_PIN_RESET;
}
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{
    if (state != GPIO_PIN_RESET) {
        port->ODR |= pin;
    } else {
        port->ODR &= ~(uint32_t)pin;
    }
    if (port == ADBMS_CS1_GPIO_Port && pin == ADBMS_CS1_Pin) {
        ams_cs(0, state == GPIO_PIN_RESET);
    }
    if (port == ADBMS_CS2_GPIO_Port && pin == ADBMS_CS2_Pin) {
        ams_cs(1, state == GPIO_PIN_RESET);
    }
}
void HAL_GPIO_TogglePin(GPIO_TypeDef *port, uint16_t pin) { port->ODR ^= pin; }

/* ---- Timers ---- */
static bool tim8On = false, tim9On = false;
static uint64_t tim9ReadUs = 0;
HAL_StatusTypeDef HAL_TIM_Base_Start(TIM_HandleTypeDef *h)
{
    if (h == &htim9) {
        tim9On = true;
        tim9ReadUs = sim_now_us();
    }
    return HAL_OK;
}
HAL_StatusTypeDef HAL_TIM_Base_Stop(TIM_HandleTypeDef *h)
{
    if (h == &htim9) {
        tim9On = false;
    }
    return HAL_OK;
}
HAL_StatusTypeDef HAL_TIM_Base_Start_IT(TIM_HandleTypeDef *h)
{
    if (h == &htim8) {
        tim8On = true;
    }
    return HAL_OK;
}
HAL_StatusTypeDef HAL_TIM_Base_Stop_IT(TIM_HandleTypeDef *h)
{
    if (h == &htim8) {
        tim8On = false;
    }
    return HAL_OK;
}
HAL_StatusTypeDef HAL_TIM_PWM_Start(TIM_HandleTypeDef *h, uint32_t c)
{
    (void)h;
    (void)c;
    return HAL_OK;
}
// delay_us() waits in a loop for this timer to count up. Every look at it takes 5 us here
TIM_TypeDef *sim_tim9(void)
{
    TIM_TypeDef *t = (TIM_TypeDef *)TIM9_BASE;
    sim_elapse_us(5);
    if (tim9On) {
        t->CNT += (uint32_t)(sim_now_us() - tim9ReadUs);
        tim9ReadUs = sim_now_us();
    }
    return t;
}

/* ---- ADC ---- */
static uint32_t *adcBuffer[2];
static uint32_t adcLength[2];
HAL_StatusTypeDef HAL_ADC_Start_DMA(ADC_HandleTypeDef *h, uint32_t *data, uint32_t length)
{
    const int i = (h == &hadc1) ? 0 : 1;
    adcBuffer[i] = data;
    adcLength[i] = length;
    return HAL_OK;
}
void hw_adc1_scan(const float *volts)
{
    static uint32_t adc1Next = 0; // Where the DMA puts the next scan
    if (adcBuffer[0] == NULL) {
        return;
    }
    for (int i = 0; i < 3; i++) {
        const float counts = volts[i] / 3.3f * 4095.0f;
        adcBuffer[0][adc1Next++] = counts < 0 ? 0 : counts > 4095 ? 4095 : (uint32_t)counts;
    }
    if (adc1Next >= adcLength[0]) {
        adc1Next = 0;
    }
}
void hw_adc_set(ADC_HandleTypeDef *h, int index, uint32_t counts)
{
    const int i = (h == &hadc1) ? 0 : 1;
    if (adcBuffer[i] != NULL && (uint32_t)index < adcLength[i]) {
        adcBuffer[i][index] = counts > 4095 ? 4095 : counts;
    }
}

/* ---- Watchdog: 20 ms nominal, as short as 14 ms with a fast LSI clock ---- */
HAL_StatusTypeDef HAL_IWDG_Refresh(IWDG_HandleTypeDef *h)
{
    (void)h;
    const uint64_t gap = sim_now_us() - hw_last_iwdg_us;
    if (gap > hw_iwdg_max_gap_us) {
        hw_iwdg_max_gap_us = (uint32_t)gap;
    }
    hw_last_iwdg_us = sim_now_us();
    return HAL_OK;
}

/* ---- Debug UART, 230400 baud ---- */
static uint8_t *uartRx = NULL;
static bool uartRxPending = false;
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *h, const uint8_t *data, uint16_t len, uint32_t timeout)
{
    (void)timeout;
    if (h != &huart2) {
        return HAL_OK;
    }
    if (hw_echo_uart) {
        static bool lineStart = true;
        for (int i = 0; i < len; i++) {
            if (data[i] == '\r') {
                continue;
            }
            if (lineStart) {
                printf("%9.3f | ", sim_now_us() / 1e6);
                lineStart = false;
            }
            putchar(data[i]);
            if (data[i] == '\n') {
                lineStart = true;
            }
        }
    }
    sim_elapse_us((uint32_t)len * 1000000u * 10u / 230400u);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_UART_Receive_DMA(UART_HandleTypeDef *h, uint8_t *data, uint16_t len)
{
    (void)len;
    if (h == &huart2) {
        uartRx = data;
    }
    return HAL_OK;
}
HAL_StatusTypeDef HAL_UART_Transmit_DMA(UART_HandleTypeDef *h, const uint8_t *d, uint16_t l)
{
    (void)h;
    (void)d;
    (void)l;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_UART_Abort(UART_HandleTypeDef *h)
{
    (void)h;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *h)
{
    (void)h;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_UART_DeInit(UART_HandleTypeDef *h)
{
    (void)h;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_LIN_SendBreak(UART_HandleTypeDef *h)
{
    (void)h;
    return HAL_OK;
}
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *h);
void hw_uart_rx(char c)
{
    if (uartRx == NULL) {
        return;
    }
    *uartRx = (uint8_t)c;
    uartRxPending = true;
    hw_run_interrupts();
}

/* ---- SPI4 to the AMS: about 1.5 Mbit/s ---- */
static int spiSide(void)
{
    const bool cs1 = !OUT(ADBMS_CS1), cs2 = !OUT(ADBMS_CS2);
    if (cs1 && cs2) {
        sim_fail("both isoSPI chip selects low");
    }
    return cs1 ? 0 : cs2 ? 1 : -1;
}
HAL_StatusTypeDef HAL_SPI_Transmit(SPI_HandleTypeDef *h, uint8_t *tx, uint16_t len, uint32_t timeout)
{
    (void)h;
    (void)timeout;
    const int side = spiSide();
    ams_transfer_start(side);
    sim_elapse_us(len * 8u * 32u / 25u); // 781 kbit/s
    ams_transfer(side, tx, NULL, len);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_SPI_TransmitReceive(SPI_HandleTypeDef *h, uint8_t *tx, uint8_t *rx, uint16_t len,
                                          uint32_t timeout)
{
    (void)h;
    (void)timeout;
    const int side = spiSide();
    ams_transfer_start(side);
    sim_elapse_us(len * 8u * 32u / 25u); // 781 kbit/s
    ams_transfer(side, tx, rx, len);
    return HAL_OK;
}

/* ---- CAN ---- */
#define FRAME_US 270 // 8 data bytes at 500 kbit/s
typedef struct {
    CAN_HandleTypeDef *handle;
    bool started, rxOn;
    uint64_t mailboxDoneUs[3];
    uint64_t busFreeUs;
    struct {
        bool on;
        uint32_t id, mask;
    } filters[28];
    // Received, but not read yet. More than 3 are lost
    struct {
        bool ext;
        uint32_t id;
        uint8_t len;
        uint8_t data[8];
    } fifo[3];
    int inFifo;
} CanBus;
static CanBus buses[2] = {{.handle = &hcan3}, {.handle = &hcan1}};
static CanBus *busOf(const CAN_HandleTypeDef *h) { return h == &hcan3 ? &buses[0] : &buses[1]; }
#define NEVER UINT64_MAX

HAL_StatusTypeDef HAL_CAN_ConfigFilter(CAN_HandleTypeDef *h, const CAN_FilterTypeDef *f)
{
    CanBus *b = busOf(h);
    if (f->FilterScale != CAN_FILTERSCALE_32BIT || f->FilterMode != CAN_FILTERMODE_IDMASK) {
        sim_fail("filter mode not simulated");
    }
    if (h->State != HAL_CAN_STATE_READY && h->State != HAL_CAN_STATE_LISTENING) {
        return HAL_ERROR;
    }
    b->filters[f->FilterBank].on = (f->FilterActivation != DISABLE);
    b->filters[f->FilterBank].id = (f->FilterIdHigh << 16) | (f->FilterIdLow & 0xFFFF);
    b->filters[f->FilterBank].mask = (f->FilterMaskIdHigh << 16) | (f->FilterMaskIdLow & 0xFFFF);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_CAN_Start(CAN_HandleTypeDef *h)
{
    if (h->State != HAL_CAN_STATE_READY) {
        return HAL_ERROR;
    }
    h->State = HAL_CAN_STATE_LISTENING;
    busOf(h)->started = true;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_CAN_ActivateNotification(CAN_HandleTypeDef *h, uint32_t its)
{
    if (its & CAN_IT_RX_FIFO0_MSG_PENDING) {
        busOf(h)->rxOn = true;
    }
    return HAL_OK;
}
HAL_CAN_StateTypeDef HAL_CAN_GetState(const CAN_HandleTypeDef *h) { return h->State; }
uint32_t HAL_CAN_GetTxMailboxesFreeLevel(const CAN_HandleTypeDef *h)
{
    uint32_t n = 0;
    for (int i = 0; i < 3; i++) {
        n += busOf(h)->mailboxDoneUs[i] <= sim_now_us();
    }
    return n;
}
HAL_StatusTypeDef HAL_CAN_AddTxMessage(CAN_HandleTypeDef *h, const CAN_TxHeaderTypeDef *hd, const uint8_t data[],
                                       uint32_t *mailbox)
{
    CanBus *b = busOf(h);
    if (!b->started) {
        return HAL_ERROR;
    }
    for (int i = 0; i < 3; i++) {
        if (b->mailboxDoneUs[i] <= sim_now_us()) {
            if (h == &hcan3 &&
                hw_can_dead) { // Without automatic retransmission a frame that nobody acknowledges is lost
                b->mailboxDoneUs[i] = h->Init.AutoRetransmission == ENABLE ? NEVER : sim_now_us() + FRAME_US;
            } else {
                const uint64_t start = b->busFreeUs > sim_now_us() ? b->busFreeUs : sim_now_us();
                b->busFreeUs = start + FRAME_US;
                b->mailboxDoneUs[i] = b->busFreeUs;
                plant_can_tx(h, hd->IDE == CAN_ID_EXT ? hd->ExtId : hd->StdId, (uint8_t)hd->DLC, data);
            }
            *mailbox = 1u << i;
            return HAL_OK;
        }
    }
    return HAL_ERROR;
}
HAL_StatusTypeDef HAL_CAN_AbortTxRequest(CAN_HandleTypeDef *h, uint32_t mailboxes)
{
    for (int i = 0; i < 3; i++) {
        if (mailboxes & (1u << i)) {
            busOf(h)->mailboxDoneUs[i] = 0;
        }
    }
    return HAL_OK;
}
HAL_StatusTypeDef HAL_CAN_GetRxMessage(CAN_HandleTypeDef *h, uint32_t fifo, CAN_RxHeaderTypeDef *hd, uint8_t data[])
{
    (void)fifo;
    CanBus *b = busOf(h);
    if (b->inFifo == 0) {
        return HAL_ERROR;
    }
    memset(hd, 0, sizeof(*hd));
    hd->IDE = b->fifo[0].ext ? CAN_ID_EXT : CAN_ID_STD;
    if (b->fifo[0].ext) {
        hd->ExtId = b->fifo[0].id;
    } else {
        hd->StdId = b->fifo[0].id;
    }
    hd->DLC = b->fifo[0].len;
    memcpy(data, b->fifo[0].data, 8);
    b->inFifo--;
    memmove(&b->fifo[0], &b->fifo[1], 2 * sizeof(b->fifo[0]));
    return HAL_OK;
}
void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *h);
void hw_can_rx(CAN_HandleTypeDef *h, bool ext, uint32_t id, uint8_t len, const void *data)
{
    CanBus *b = busOf(h);
    if (!b->started || !b->rxOn) {
        return;
    }
    // The 2026 car proves that the IVT's standard frames pass the generated filters, which only look at extended ID bits,
    // so a standard frame isn't compared with those
    const uint32_t reg = ext ? (id << 3) | 4u : id << 21, compared = ext ? 0xFFFFFFFEu : 0xFFE00006u;
    bool accepted = false;
    for (int i = 0; i < 28; i++) {
        accepted |= b->filters[i].on && ((reg ^ b->filters[i].id) & b->filters[i].mask & compared) == 0;
    }
    if (!accepted || b->inFifo == 3) {
        return;
    }
    b->fifo[b->inFifo].ext = ext;
    b->fifo[b->inFifo].id = id;
    b->fifo[b->inFifo].len = len;
    memset(b->fifo[b->inFifo].data, 0, 8);
    memcpy(b->fifo[b->inFifo].data, data, len);
    b->inFifo++;
    hw_run_interrupts();
}

// The receive interrupts, unless they are masked. Then they wait, for the scheduler to start
void hw_run_interrupts(void)
{
    if (sim_interrupts_masked()) {
        return;
    }
    if (uartRxPending) {
        uartRxPending = false;
        HAL_UART_RxCpltCallback(&huart2);
    }
    for (int i = 0; i < 2; i++) {
        for (int n = 0; n < 3 && buses[i].inFifo > 0; n++) {
            HAL_CAN_RxFifo0MsgPendingCallback(buses[i].handle);
        }
    }
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *h);
void hw_1ms(void)
{
    hw_run_interrupts();
    // Error passive once nobody has acknowledged a frame for a few ms
    CanBus *b = &buses[0];
    if (!hw_can_dead) { // Frames that are still in the mailboxes go out as soon as somebody is there again
        for (int i = 0; i < 3; i++) {
            if (b->mailboxDoneUs[i] == NEVER) {
                b->mailboxDoneUs[i] = sim_now_us() + (uint64_t)(i + 1) * FRAME_US;
            }
        }
    }
    const bool stuck =
        hw_can_dead && (b->mailboxDoneUs[0] == NEVER || b->mailboxDoneUs[1] == NEVER || b->mailboxDoneUs[2] == NEVER);
    if (stuck) {
        hcan3.Instance->ESR |= CAN_ESR_EPVF;
    } else {
        hcan3.Instance->ESR &= ~CAN_ESR_EPVF;
    }
    if (tim8On && sim_ms() % 125 == 0 && !sim_interrupts_masked()) {
        HAL_TIM_PeriodElapsedCallback(&htim8);
    }
}

/* ---- Finding races: now and then the next tick comes right at the start of a function or the end of a critical section ---- */
static bool inHook = false;
void sim_maybe_preempt(void)
{
    if (hw_preempt_one_in == 0 || inHook || !sim_scheduler_running() || sim_in_isr() || sim_interrupts_masked()) {
        return;
    }
    static uint64_t notBeforeUs = 0; // Or code that calls many small functions would look much slower than it is
    if (sim_now_us() < notBeforeUs || sim_rand() % (uint32_t)hw_preempt_one_in != 0) {
        return;
    }
    sim_elapse_us(1000 - (uint32_t)(sim_now_us() % 1000));
    notBeforeUs = sim_now_us() + 1500 + sim_rand() % 4000;
}
void __cyg_profile_func_enter(void *f, void *c)
{
    (void)f;
    (void)c;
    sim_maybe_preempt();
}
void __cyg_profile_func_exit(void *f, void *c)
{
    (void)f;
    (void)c;
}

void sim_map_registers(void)
{
    static const struct {
        uintptr_t base;
        size_t size;
    } areas[] = {
        {0x40000000, 0x00080000}, {0x50000000, 0x00061000}, {0xE000E000, 0x1000},
        {0xE0042000, 0x1000},     {0x1FF00000, 0x10000},
    };
    for (size_t i = 0; i < sizeof(areas) / sizeof(areas[0]); i++) {
        void *p = mmap((void *)areas[i].base, areas[i].size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != (void *)areas[i].base) {
            fprintf(stderr, "can't map registers at 0x%lx\n", (unsigned long)areas[i].base);
        }
    }
}
