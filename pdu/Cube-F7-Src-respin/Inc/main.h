/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
  ******************************************************************************
  * This notice applies to any and all portions of this file
  * that are not between comment pairs USER CODE BEGIN and
  * USER CODE END. Other portions of this file, whether 
  * inserted by the user or by software development tools
  * are owned by their respective copyright owners.
  *
  * Copyright (c) 2018 STMicroelectronics International N.V. 
  * All rights reserved.
  *
  * Redistribution and use in source and binary forms, with or without 
  * modification, are permitted, provided that the following conditions are met:
  *
  * 1. Redistribution of source code must retain the above copyright notice, 
  *    this list of conditions and the following disclaimer.
  * 2. Redistributions in binary form must reproduce the above copyright notice,
  *    this list of conditions and the following disclaimer in the documentation
  *    and/or other materials provided with the distribution.
  * 3. Neither the name of STMicroelectronics nor the names of other 
  *    contributors to this software may be used to endorse or promote products 
  *    derived from this software without specific written permission.
  * 4. This software, including modifications and/or derivative works of this 
  *    software, must execute solely and exclusively on microcontroller or
  *    microprocessor devices manufactured by or for STMicroelectronics.
  * 5. Redistribution and use of this software other than as permitted under 
  *    this license is void and will automatically terminate your rights under 
  *    this license. 
  *
  * THIS SOFTWARE IS PROVIDED BY STMICROELECTRONICS AND CONTRIBUTORS "AS IS" 
  * AND ANY EXPRESS, IMPLIED OR STATUTORY WARRANTIES, INCLUDING, BUT NOT 
  * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A 
  * PARTICULAR PURPOSE AND NON-INFRINGEMENT OF THIRD PARTY INTELLECTUAL PROPERTY
  * RIGHTS ARE DISCLAIMED TO THE FULLEST EXTENT PERMITTED BY LAW. IN NO EVENT 
  * SHALL STMICROELECTRONICS OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
  * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
  * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, 
  * OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF 
  * LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING 
  * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE,
  * EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32f7xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */
/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */
/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
#define MCU_IN_LC3_Pin GPIO_PIN_2
#define MCU_IN_LC3_GPIO_Port GPIOE
#define MCU_IN_LC4_Pin GPIO_PIN_3
#define MCU_IN_LC4_GPIO_Port GPIOE
#define MCU_IN_LC5_Pin GPIO_PIN_4
#define MCU_IN_LC5_GPIO_Port GPIOE
#define MCU_IN_LC6_Pin GPIO_PIN_5
#define MCU_IN_LC6_GPIO_Port GPIOE
#define MCU_IN_LC7_Pin GPIO_PIN_6
#define MCU_IN_LC7_GPIO_Port GPIOE
#define ADC_NTC_FET_D_Pin GPIO_PIN_1
#define ADC_NTC_FET_D_GPIO_Port GPIOC
#define ADC_NTC_FET_B_Pin GPIO_PIN_2
#define ADC_NTC_FET_B_GPIO_Port GPIOC
#define ADC_NTC_CHG_Pin GPIO_PIN_3
#define ADC_NTC_CHG_GPIO_Port GPIOC
#define ADC_V_BUS_Pin GPIO_PIN_0
#define ADC_V_BUS_GPIO_Port GPIOA
#define ADC_V_DCDC_Pin GPIO_PIN_1
#define ADC_V_DCDC_GPIO_Port GPIOA
#define ADC_V_LIPO_Pin GPIO_PIN_2
#define ADC_V_LIPO_GPIO_Port GPIOA
#define ADC_IS_Pin GPIO_PIN_3
#define ADC_IS_GPIO_Port GPIOA
#define ADC_I_DCDC_Pin GPIO_PIN_4
#define ADC_I_DCDC_GPIO_Port GPIOA
#define ADC_I_LIPO_Pin GPIO_PIN_5
#define ADC_I_LIPO_GPIO_Port GPIOA
#define ADC_IMON_DCDC_Pin GPIO_PIN_6
#define ADC_IMON_DCDC_GPIO_Port GPIOA
#define ADC_IMON_LIPO_Pin GPIO_PIN_7
#define ADC_IMON_LIPO_GPIO_Port GPIOA
#define LIPO_THERM_Pin GPIO_PIN_5
#define LIPO_THERM_GPIO_Port GPIOC
#define MCU_IN_LC8_Pin GPIO_PIN_7
#define MCU_IN_LC8_GPIO_Port GPIOE
#define MCU_MUX_S2_Pin GPIO_PIN_8
#define MCU_MUX_S2_GPIO_Port GPIOE
#define MCU_MUX_S1_Pin GPIO_PIN_9
#define MCU_MUX_S1_GPIO_Port GPIOE
#define MCU_MUX_S0_Pin GPIO_PIN_10
#define MCU_MUX_S0_GPIO_Port GPIOE
#define MCU_IN_MC7_Pin GPIO_PIN_11
#define MCU_IN_MC7_GPIO_Port GPIOE
#define MCU_IN_MC8_Pin GPIO_PIN_12
#define MCU_IN_MC8_GPIO_Port GPIOE
#define MCU_MUX_E0_N_Pin GPIO_PIN_13
#define MCU_MUX_E0_N_GPIO_Port GPIOE
#define MCU_MUX_E1_N_Pin GPIO_PIN_14
#define MCU_MUX_E1_N_GPIO_Port GPIOE
#define CHG_PG_N_Pin GPIO_PIN_12
#define CHG_PG_N_GPIO_Port GPIOB
#define DSEL_Pin GPIO_PIN_13
#define DSEL_GPIO_Port GPIOB
#define DEN_Pin GPIO_PIN_14
#define DEN_GPIO_Port GPIOB
#define MCU_IN_HC7_Pin GPIO_PIN_15
#define MCU_IN_HC7_GPIO_Port GPIOB
#define MCU_IN_MC1_Pin GPIO_PIN_8
#define MCU_IN_MC1_GPIO_Port GPIOD
#define MCU_IN_MC2_Pin GPIO_PIN_9
#define MCU_IN_MC2_GPIO_Port GPIOD
#define MCU_IN_MC3_Pin GPIO_PIN_10
#define MCU_IN_MC3_GPIO_Port GPIOD
#define MCU_IN_MC4_Pin GPIO_PIN_11
#define MCU_IN_MC4_GPIO_Port GPIOD
#define MCU_IN_HC5_Pin GPIO_PIN_12
#define MCU_IN_HC5_GPIO_Port GPIOD
#define MCU_IN_HC6_Pin GPIO_PIN_13
#define MCU_IN_HC6_GPIO_Port GPIOD
#define MCU_IN_MC5_Pin GPIO_PIN_14
#define MCU_IN_MC5_GPIO_Port GPIOD
#define MCU_IN_MC6_Pin GPIO_PIN_15
#define MCU_IN_MC6_GPIO_Port GPIOD
#define MCU_IN_HC1_Pin GPIO_PIN_6
#define MCU_IN_HC1_GPIO_Port GPIOC
#define MCU_IN_HC2_Pin GPIO_PIN_7
#define MCU_IN_HC2_GPIO_Port GPIOC
#define MCU_IN_HC3_Pin GPIO_PIN_8
#define MCU_IN_HC3_GPIO_Port GPIOC
#define MCU_IN_HC4_Pin GPIO_PIN_9
#define MCU_IN_HC4_GPIO_Port GPIOC
#define MCU_DCDC_PATH_OFF_Pin GPIO_PIN_8
#define MCU_DCDC_PATH_OFF_GPIO_Port GPIOA
#define MCU_CHG_EN_Pin GPIO_PIN_9
#define MCU_CHG_EN_GPIO_Port GPIOA
#define CHG_STAT1_Pin GPIO_PIN_10
#define CHG_STAT1_GPIO_Port GPIOA
#define CHG_STAT2_Pin GPIO_PIN_11
#define CHG_STAT2_GPIO_Port GPIOA
#define TEMP_ALERT_Pin GPIO_PIN_12
#define TEMP_ALERT_GPIO_Port GPIOA
#define SWDIO_Pin GPIO_PIN_13
#define SWDIO_GPIO_Port GPIOA
#define SWCLK_Pin GPIO_PIN_14
#define SWCLK_GPIO_Port GPIOA
#define MCU_BAT_DISC_Pin GPIO_PIN_15
#define MCU_BAT_DISC_GPIO_Port GPIOA
#define BUT3_Pin GPIO_PIN_0
#define BUT3_GPIO_Port GPIOD
#define BUT2_Pin GPIO_PIN_1
#define BUT2_GPIO_Port GPIOD
#define BUT1_Pin GPIO_PIN_2
#define BUT1_GPIO_Port GPIOD
#define LED_R_Pin GPIO_PIN_3
#define LED_R_GPIO_Port GPIOD
#define LED_Y_Pin GPIO_PIN_4
#define LED_Y_GPIO_Port GPIOD
#define LED_B_Pin GPIO_PIN_5
#define LED_B_GPIO_Port GPIOD
#define CHG_INT_N_Pin GPIO_PIN_6
#define CHG_INT_N_GPIO_Port GPIOD
#define CAN_RX_Pin GPIO_PIN_3
#define CAN_RX_GPIO_Port GPIOB
#define CAN_TX_Pin GPIO_PIN_4
#define CAN_TX_GPIO_Port GPIOB
#define LIPO_FLT_N_Pin GPIO_PIN_5
#define LIPO_FLT_N_GPIO_Port GPIOB
#define DCDC_FLT_N_Pin GPIO_PIN_8
#define DCDC_FLT_N_GPIO_Port GPIOB
#define MCU_IN_LC1_Pin GPIO_PIN_0
#define MCU_IN_LC1_GPIO_Port GPIOE
#define MCU_IN_LC2_Pin GPIO_PIN_1
#define MCU_IN_LC2_GPIO_Port GPIOE
/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */

/************************ (C) COPYRIGHT STMicroelectronics *****END OF FILE****/
