/*
 * PC test stand-in for pdu/Inc/bsp.h (see pdu/Test/loadChannelsTest.c). Not part of the firmware build.
 * Only what loadChannels.c uses: a GPIO port that remembers what was written to it, the millisecond counter and
 * one fake pin per load. The real pin of each load is in the real bsp.h / main.h and is not what is tested here.
 */
#ifndef TEST_STUB_BSP_H_
#define TEST_STUB_BSP_H_

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint32_t ODR;
} GPIO_TypeDef;

typedef enum {
    GPIO_PIN_RESET = 0,
    GPIO_PIN_SET
} GPIO_PinState;

void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state);
uint32_t HAL_GetTick(void);

// Interrupt masking: nothing to mask on a PC, the test is single threaded
static inline uint32_t __get_PRIMASK(void) { return 0U; }
static inline void __disable_irq(void) {}
static inline void __set_PRIMASK(uint32_t primask) { (void)primask; }

#define ACC_FANS_ALLOWED (1)

extern GPIO_TypeDef testPortHc;
extern GPIO_TypeDef testPortMc;
extern GPIO_TypeDef testPortLc;

#define PUMP_1_CH               MCU_IN_HC1
#define PUMP_2_CH               MCU_IN_HC2
#define RADIATOR_1_CH           MCU_IN_HC3
#define RADIATOR_2_CH           MCU_IN_HC4
#define DCDC_FANS_CH            MCU_IN_HC5
#define ACC_FANS_1_CH           MCU_IN_HC6
#define ACC_FANS_2_CH           MCU_IN_HC7
#define VCU_CH                  MCU_IN_MC1
#define BMU_CH                  MCU_IN_MC2
#define INVERTER_CH             MCU_IN_MC3
#define MOTEC_CH                MCU_IN_MC4
#define ACC_FANS_3_CH           MCU_IN_MC5
#define SPARE_MC6_CH            MCU_IN_MC6
#define SPARE_MC7_CH            MCU_IN_MC7
#define SPARE_MC8_CH            MCU_IN_MC8
#define BRAKE_LIGHT_CH          MCU_IN_LC1
#define TRANSPONDER_CH          MCU_IN_LC2
#define LAP_BEACON_CH           MCU_IN_LC3
#define RADIO_CH                MCU_IN_LC4
#define SPARE_LC5_CH            MCU_IN_LC5
#define SPARE_LC6_CH            MCU_IN_LC6
#define SPARE_LC7_CH            MCU_IN_LC7
#define SPARE_LC8_CH            MCU_IN_LC8

#define MCU_IN_HC1_GPIO_Port    (&testPortHc)
#define MCU_IN_HC1_Pin          ((uint16_t)(1U << 0))
#define MCU_IN_HC2_GPIO_Port    (&testPortHc)
#define MCU_IN_HC2_Pin          ((uint16_t)(1U << 1))
#define MCU_IN_HC3_GPIO_Port    (&testPortHc)
#define MCU_IN_HC3_Pin          ((uint16_t)(1U << 2))
#define MCU_IN_HC4_GPIO_Port    (&testPortHc)
#define MCU_IN_HC4_Pin          ((uint16_t)(1U << 3))
#define MCU_IN_HC5_GPIO_Port    (&testPortHc)
#define MCU_IN_HC5_Pin          ((uint16_t)(1U << 4))
#define MCU_IN_HC6_GPIO_Port    (&testPortHc)
#define MCU_IN_HC6_Pin          ((uint16_t)(1U << 5))
#define MCU_IN_HC7_GPIO_Port    (&testPortHc)
#define MCU_IN_HC7_Pin          ((uint16_t)(1U << 6))

#define MCU_IN_MC1_GPIO_Port    (&testPortMc)
#define MCU_IN_MC1_Pin          ((uint16_t)(1U << 0))
#define MCU_IN_MC2_GPIO_Port    (&testPortMc)
#define MCU_IN_MC2_Pin          ((uint16_t)(1U << 1))
#define MCU_IN_MC3_GPIO_Port    (&testPortMc)
#define MCU_IN_MC3_Pin          ((uint16_t)(1U << 2))
#define MCU_IN_MC4_GPIO_Port    (&testPortMc)
#define MCU_IN_MC4_Pin          ((uint16_t)(1U << 3))
#define MCU_IN_MC5_GPIO_Port    (&testPortMc)
#define MCU_IN_MC5_Pin          ((uint16_t)(1U << 4))
#define MCU_IN_MC6_GPIO_Port    (&testPortMc)
#define MCU_IN_MC6_Pin          ((uint16_t)(1U << 5))
#define MCU_IN_MC7_GPIO_Port    (&testPortMc)
#define MCU_IN_MC7_Pin          ((uint16_t)(1U << 6))
#define MCU_IN_MC8_GPIO_Port    (&testPortMc)
#define MCU_IN_MC8_Pin          ((uint16_t)(1U << 7))

#define MCU_IN_LC1_GPIO_Port    (&testPortLc)
#define MCU_IN_LC1_Pin          ((uint16_t)(1U << 0))
#define MCU_IN_LC2_GPIO_Port    (&testPortLc)
#define MCU_IN_LC2_Pin          ((uint16_t)(1U << 1))
#define MCU_IN_LC3_GPIO_Port    (&testPortLc)
#define MCU_IN_LC3_Pin          ((uint16_t)(1U << 2))
#define MCU_IN_LC4_GPIO_Port    (&testPortLc)
#define MCU_IN_LC4_Pin          ((uint16_t)(1U << 3))
#define MCU_IN_LC5_GPIO_Port    (&testPortLc)
#define MCU_IN_LC5_Pin          ((uint16_t)(1U << 4))
#define MCU_IN_LC6_GPIO_Port    (&testPortLc)
#define MCU_IN_LC6_Pin          ((uint16_t)(1U << 5))
#define MCU_IN_LC7_GPIO_Port    (&testPortLc)
#define MCU_IN_LC7_Pin          ((uint16_t)(1U << 6))
#define MCU_IN_LC8_GPIO_Port    (&testPortLc)
#define MCU_IN_LC8_Pin          ((uint16_t)(1U << 7))

#endif /* TEST_STUB_BSP_H_ */
