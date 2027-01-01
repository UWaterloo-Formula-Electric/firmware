/**
 *****************************************************************************
 * @file    tssi.c
 * @brief   Tractive System Status Indicator, the light on the main hoop
 * @details Green while there's no fault. An AMS or IMD fault turns green off and flashes red (EV.6.1.7). It must stay
 * this way until a manual reset (EV.8.3.5, EV.8.6.5). These faults keep HV off until BMU is power cycled.
 ******************************************************************************
 */

#include "tssi.h"

#include "bsp.h"

void tssiInit(void)
{
#if IS_BOARD_F7
    TSSI_GREEN_ON;
    TSSI_RED_OFF;
#endif
}

void tssiSetFault(void)
{
#if IS_BOARD_F7
    TSSI_GREEN_OFF;
    TSSI_RED_ON; // TIM8 toggles pin 8 times per second (flashes at 4 Hz)
#endif
}
