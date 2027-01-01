/* Included before every firmware file: replaces the few things that need the real chip */
#ifndef SIM_PRE_H
#define SIM_PRE_H
#include "stm32f7xx_hal.h"
uint32_t sim_get_ipsr(void);
void sim_system_reset(void);
TIM_TypeDef *sim_tim9(void);
#define __get_IPSR sim_get_ipsr
#undef NVIC_SystemReset
#define NVIC_SystemReset sim_system_reset
#undef TIM9
#define TIM9                               sim_tim9()
#define SCB_CleanDCache_by_Addr(a, n)      ((void)(a))
#define SCB_InvalidateDCache_by_Addr(a, n) ((void)(a))
#define SCB_EnableICache()                 ((void)0)
#define SCB_EnableDCache()                 ((void)0)
#endif
