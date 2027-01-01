/**
  *****************************************************************************
  * @file    bsp.h
  * @author  Richard Matthews
  * @brief   Board support package (BSP) header file.
  * @details This header file is a simple BSP, specifying which hardware to use
  * on different build targets. Instead of directly refering to hardware in
  * source code, create a define here and use that, then ensure the define
  * exists for each build target it applies to.
  *
  ******************************************************************************
  */

#ifndef __BSP_H
#define __BSP_H

#include "boardTypes.h"
#include "main.h"
#include "can.h"
#include "tim.h"
#include "stdbool.h"
#include "iwdg.h"
#include "usart.h"

#if IS_BOARD_F7
#include "stm32f7xx_hal.h"
#include "spi.h"
#include "adc.h"

/*
 * 2027 BMU (STM32F767VIT6). Pin labels in main.h match the schematic net names, these map them to the names the
 * application code uses. PC0-PC2 (lamp check) are left unconfigured: their 0R links are DNP and the check is done in
 * hardware (U20, ~2.6 s after power-up)
 */
#define CONT_POS_Pin                    AIR_POS_CONTROL_Pin
#define CONT_POS_GPIO_Port              AIR_POS_CONTROL_GPIO_Port
#define CONT_NEG_Pin                    AIR_NEG_CONTROL_Pin
#define CONT_NEG_GPIO_Port              AIR_NEG_CONTROL_GPIO_Port
#define CONT_PRE_Pin                    PCDC_EN_MCU_Pin
#define CONT_PRE_GPIO_Port              PCDC_EN_MCU_GPIO_Port
#define AMS_CONT_Pin                    AMS_CONTROL_Pin
#define AMS_CONT_GPIO_Port              AMS_CONTROL_GPIO_Port
#define CONT_DC_DC_Pin                  MCU_EN_DC_Pin
#define CONT_DC_DC_GPIO_Port            MCU_EN_DC_GPIO_Port
#define TSSI_GREEN_EN_Pin               TSSIG_EN_Pin
#define TSSI_GREEN_EN_GPIO_Port         TSSIG_EN_GPIO_Port
#define TSSI_RED_EN_Pin                 TSSIR_EN_Pin
#define TSSI_RED_EN_GPIO_Port           TSSIR_EN_GPIO_Port
#define COCKPIT_BRB_SENSE_Pin           CBRB_SENSE_Pin
#define COCKPIT_BRB_SENSE_GPIO_Port     CBRB_SENSE_GPIO_Port
/* No separate HW check input anymore. TSMS_SENSE taps ILPWR, the contactor coil power the HW check used to sense */
#define HW_CHECK_SENSE_Pin              TSMS_SENSE_Pin
#define HW_CHECK_SENSE_GPIO_Port        TSMS_SENSE_GPIO_Port
/* The two ends of the isoSPI ring: channel 1 goes to the first chip, channel 2 to the last. They share the SPI bus, so
 * only one can be low at a time */
#define ISO_SPI_NSS_Pin                 ADBMS_CS1_Pin
#define ISO_SPI_NSS_GPIO_Port           ADBMS_CS1_GPIO_Port
#define ISO_SPI_FAR_NSS_Pin             ADBMS_CS2_Pin
#define ISO_SPI_FAR_NSS_GPIO_Port       ADBMS_CS2_GPIO_Port

#define CONT_POS_CLOSE	    HAL_GPIO_WritePin(CONT_POS_GPIO_Port,CONT_POS_Pin,GPIO_PIN_SET)
#define CONT_POS_OPEN	    HAL_GPIO_WritePin(CONT_POS_GPIO_Port,CONT_POS_Pin,GPIO_PIN_RESET)
#define CONT_NEG_CLOSE	    HAL_GPIO_WritePin(CONT_NEG_GPIO_Port,CONT_NEG_Pin,GPIO_PIN_SET)
#define CONT_NEG_OPEN	    HAL_GPIO_WritePin(CONT_NEG_GPIO_Port,CONT_NEG_Pin,GPIO_PIN_RESET)
#define PCDC_PC			    HAL_GPIO_WritePin(CONT_PRE_GPIO_Port,CONT_PRE_Pin,GPIO_PIN_SET)
#define PCDC_DC			    HAL_GPIO_WritePin(CONT_PRE_GPIO_Port,CONT_PRE_Pin,GPIO_PIN_RESET)
#define CONT_CHARGE_CLOSE   HAL_GPIO_WritePin(CONT_PRE_GPIO_Port,CONT_PRE_Pin,GPIO_PIN_SET)
#define CONT_CHARGE_OPEN    HAL_GPIO_WritePin(CONT_PRE_GPIO_Port,CONT_PRE_Pin,GPIO_PIN_RESET)
#define AMS_CONT_CLOSE      HAL_GPIO_WritePin(AMS_CONT_GPIO_Port,AMS_CONT_Pin,GPIO_PIN_SET)
#define AMS_CONT_OPEN       HAL_GPIO_WritePin(AMS_CONT_GPIO_Port,AMS_CONT_Pin,GPIO_PIN_RESET)
#define DC_DC_ON            HAL_GPIO_WritePin(CONT_DC_DC_GPIO_Port,CONT_DC_DC_Pin,GPIO_PIN_SET);
#define DC_DC_OFF           HAL_GPIO_WritePin(CONT_DC_DC_GPIO_Port,CONT_DC_DC_Pin,GPIO_PIN_RESET);
#define TSSI_GREEN_ON       HAL_GPIO_WritePin(TSSI_GREEN_EN_GPIO_Port, TSSI_GREEN_EN_Pin, GPIO_PIN_SET)
#define TSSI_GREEN_OFF      HAL_GPIO_WritePin(TSSI_GREEN_EN_GPIO_Port, TSSI_GREEN_EN_Pin, GPIO_PIN_RESET)
#define TSSI_RED_ON         HAL_TIM_Base_Start_IT(&TSSI_TIMER_HANDLE);
#define TSSI_RED_OFF        HAL_TIM_Base_Stop_IT(&TSSI_TIMER_HANDLE);
#define DEBUG_UART_HANDLE huart2
#define CAN_HANDLE hcan3
#define CHARGER_CAN_HANDLE hcan1
#define STATS_TIM_HANDLE htim7          // FreeRTOS run-time stats (prescaler set in common/Src/debug.c)
#define ISO_SPI_HANDLE hspi4
#define IMD_TIM_HANDLE htim3
#define IMD_TIM_INSTANCE TIM3
#define BRAKE_ADC_HANDLE hadc2          // CUR_MCU then BRK_MCU, one scan per BRAKE_TIM_ADC_HANDLE trigger
#define BRAKE_TIM_ADC_HANDLE htim6
#define DEBUG_LED_PIN LED_B_Pin
#define DEBUG_LED_PORT LED_B_GPIO_Port
#define ERROR_LED_PIN LED_R_Pin
#define ERROR_LED_PORT LED_R_GPIO_Port
#define IWDG_HANDLE hiwdg
#define DELAY_TIMER htim9
#define DELAY_TIMER_INSTANCE TIM9
#define FAN_HANDLE htim12
#define CONT_SENSE_ADC_HANDLE hadc1     // AIR_NEG_SENSE, AIR_POS_SENSE, ADC_V_GLV, see contactorThermistorIndex_e
/* LIN: huart5 (PB12 RX / PB13 TX, 19200) and htim2 (free-running, 1 MHz), as linDriver expects. Not used yet */
#define TSSI_TIMER_HANDLE htim8

/* Fan tach input capture, 1 MHz tick on both timers (TIM1 on APB2 /200, TIM4 on APB1 /100) */
#define FAN_TACH_1_TIM_HANDLE htim1     // CH3 = FanTach_1 (PA10)
#define FAN_TACH_2_5_TIM_HANDLE htim4   // CH1-CH4 = FanTach_2 to FanTach_5 (PD12-PD15)
#define FAN_TACH_TIMER_TICK_HZ 1000000U

/* Analog scaling */
#define CONT_SENSE_VOLTS_PER_AMP 2.0f   // 10 mR shunt x INA180A4 (200 V/V), tops out at 1.65 A
#define V_GLV_DIVIDER_RATIO 6.12f       // R159/R160 100k/20k, plus 2% cuz fast adc
#define BRAKE_SENSE_DIVIDER_RATIO 2.0f  // 220k/220k between the brake pressure sensor and BRK_MCU
#define BSPD_CURRENT_VOLTS_PER_AMP (0.008f * 50.0f * 2.0f / 3.0f) // 8 mV/A hall x INA186A2 (50 V/V) x R212/R213 10k/20k

typedef enum taskId_e{
    FSM_TASK_ID = 1,                // 1
    BATTERY_TASK_ID,                // 2
    BSPD_SENSE_TASK_ID,             // 3
    HV_MEASURE_TASK_ID,             // 4
    IMD_TASK_ID,                    // 5
    FAULT_TASK_ID,                  // 6
    SOC_TASK_ID,                    // 7
    CAN_CELL_SEND_TASK_ID,          // 8
    CONT_CURRENT_SENSE_TASK_ID,     // 9
}taskId_e;

#elif IS_BOARD_NUCLEO_F7
#include "stm32f7xx_hal.h"
#include "spi.h"

#define STATS_TIM_HANDLE htim3
#define DEBUG_UART_HANDLE huart3
#define CAN_HANDLE hcan1
#define CHARGER_CAN_HANDLE hcan1
#define DEBUG_LED_PIN LD2_Pin
#define DEBUG_LED_PORT LD2_GPIO_Port
#define ERROR_LED_PIN LD3_Pin
#define ERROR_LED_PORT LD3_GPIO_Port
#define IWDG_HANDLE hiwdg
#define ISO_SPI_HANDLE hspi4
#define FAN_HANDLE htim10

#define CONT_POS_CLOSE	  asm("NOP")
#define CONT_POS_OPEN	  asm("NOP")
#define CONT_NEG_CLOSE	  asm("NOP")
#define CONT_NEG_OPEN	  asm("NOP")
#define PCDC_PC	          asm("NOP")
#define PCDC_DC           asm("NOP")
#define CONT_CHARGE_CLOSE asm("NOP")
#define CONT_CHARGE_OPEN  asm("NOP")
#define DC_DC_ON          asm("NOP")
#define DC_DC_OFF         asm("NOP")

#else

#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)
#pragma message "BOARD_TYPE_NUCLEO_F7: " #BOARD_TYPE_NUCLEO_F7
#error Compiling for unkown board type

#endif

// Comment out to remove debug printing
#define DEBUG_ON

// Comment out to remove error printing
#define ERROR_PRINT_ON

#define CONSOLE_PRINT_ON

/*
 * Set to 1 when flashing the charge cart's BMU. Must be 0 on the car
 * - The car-only IL points (BOTS, BSPD) always read OK. The rest are wired on the cart and still checked: CBRB is
 *   the IMD latch there (the cart harness jumpers IL F to IL G), and TSMS goes through the cart's breakout
 * - CBRB dropping is an HV fault, not a cockpit BRB press, since the cart has no cockpit BRB
 * - Heartbeat checks are off from boot, since the PDU, VCU and DCU aren't there
 */
#define CHARGE_CART_MODE (0)

#endif /* __BSP_H */
