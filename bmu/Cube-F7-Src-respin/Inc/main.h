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
#define BOTS_SENSE_Pin GPIO_PIN_3
#define BOTS_SENSE_GPIO_Port GPIOE
#define AMS_SENSE_Pin GPIO_PIN_4
#define AMS_SENSE_GPIO_Port GPIOE
#define AIR_NEG_SENSE_Pin GPIO_PIN_0
#define AIR_NEG_SENSE_GPIO_Port GPIOA
#define AIR_POS_SENSE_Pin GPIO_PIN_1
#define AIR_POS_SENSE_GPIO_Port GPIOA
#define ADBMS_CS2_Pin GPIO_PIN_4
#define ADBMS_CS2_GPIO_Port GPIOA
#define ADC_V_GLV_Pin GPIO_PIN_6
#define ADC_V_GLV_GPIO_Port GPIOA
#define MCU_EN_DC_Pin GPIO_PIN_4
#define MCU_EN_DC_GPIO_Port GPIOC
#define CUR_MCU_Pin GPIO_PIN_5
#define CUR_MCU_GPIO_Port GPIOC
#define BRK_MCU_Pin GPIO_PIN_0
#define BRK_MCU_GPIO_Port GPIOB
#define BUT1_Pin GPIO_PIN_1
#define BUT1_GPIO_Port GPIOB
#define BUT2_Pin GPIO_PIN_2
#define BUT2_GPIO_Port GPIOB
#define BUT3_Pin GPIO_PIN_7
#define BUT3_GPIO_Port GPIOE
#define LED_R_Pin GPIO_PIN_8
#define LED_R_GPIO_Port GPIOE
#define LED_Y_Pin GPIO_PIN_9
#define LED_Y_GPIO_Port GPIOE
#define LED_B_Pin GPIO_PIN_10
#define LED_B_GPIO_Port GPIOE
#define ADBMS_CS1_Pin GPIO_PIN_11
#define ADBMS_CS1_GPIO_Port GPIOE
#define ADBMS_SCK_Pin GPIO_PIN_12
#define ADBMS_SCK_GPIO_Port GPIOE
#define ADBMS_POCI_Pin GPIO_PIN_13
#define ADBMS_POCI_GPIO_Port GPIOE
#define ADBMS_PICO_Pin GPIO_PIN_14
#define ADBMS_PICO_GPIO_Port GPIOE
#define ACC_SENSE_Pin GPIO_PIN_15
#define ACC_SENSE_GPIO_Port GPIOE
#define BSPD_SENSE_Pin GPIO_PIN_11
#define BSPD_SENSE_GPIO_Port GPIOB
#define LIN_RX_Pin GPIO_PIN_12
#define LIN_RX_GPIO_Port GPIOB
#define LIN_TX_Pin GPIO_PIN_13
#define LIN_TX_GPIO_Port GPIOB
#define FAN_PWM_Pin GPIO_PIN_14
#define FAN_PWM_GPIO_Port GPIOB
#define HVD_SENSE_Pin GPIO_PIN_8
#define HVD_SENSE_GPIO_Port GPIOD
#define TSSIG_EN_Pin GPIO_PIN_9
#define TSSIG_EN_GPIO_Port GPIOD
#define TSSIR_EN_Pin GPIO_PIN_10
#define TSSIR_EN_GPIO_Port GPIOD
#define FanTach_2_Pin GPIO_PIN_12
#define FanTach_2_GPIO_Port GPIOD
#define FanTach_3_Pin GPIO_PIN_13
#define FanTach_3_GPIO_Port GPIOD
#define FanTach_4_Pin GPIO_PIN_14
#define FanTach_4_GPIO_Port GPIOD
#define FanTach_5_Pin GPIO_PIN_15
#define FanTach_5_GPIO_Port GPIOD
#define ADBMS_INTR1_Pin GPIO_PIN_6
#define ADBMS_INTR1_GPIO_Port GPIOC
#define ADBMS_WAKE1_Pin GPIO_PIN_7
#define ADBMS_WAKE1_GPIO_Port GPIOC
#define IMD_SENSE_Pin GPIO_PIN_8
#define IMD_SENSE_GPIO_Port GPIOC
#define FanTach_1_Pin GPIO_PIN_10
#define FanTach_1_GPIO_Port GPIOA
#define ADBMS_INTR2_Pin GPIO_PIN_11
#define ADBMS_INTR2_GPIO_Port GPIOC
#define ADBMS_WAKE2_Pin GPIO_PIN_12
#define ADBMS_WAKE2_GPIO_Port GPIOC
#define CBRB_SENSE_Pin GPIO_PIN_0
#define CBRB_SENSE_GPIO_Port GPIOD
#define PCDC_EN_MCU_Pin GPIO_PIN_1
#define PCDC_EN_MCU_GPIO_Port GPIOD
#define AMS_CONTROL_Pin GPIO_PIN_2
#define AMS_CONTROL_GPIO_Port GPIOD
#define AIR_POS_CONTROL_Pin GPIO_PIN_4
#define AIR_POS_CONTROL_GPIO_Port GPIOD
#define AIR_NEG_CONTROL_Pin GPIO_PIN_6
#define AIR_NEG_CONTROL_GPIO_Port GPIOD
#define TSMS_SENSE_Pin GPIO_PIN_7
#define TSMS_SENSE_GPIO_Port GPIOD

/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
