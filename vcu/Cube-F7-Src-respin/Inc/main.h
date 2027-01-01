/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
  ******************************************************************************
  * @attention
  *
  * <h2><center>&copy; Copyright (c) 2019 STMicroelectronics.
  * All rights reserved.</center></h2>
  *
  * This software component is licensed by ST under Ultimate Liberty license
  * SLA0044, the "License"; You may not use this file except in compliance with
  * the License. You may obtain a copy of the License at:
  *                             www.st.com/SLA0044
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
#include "generalErrorHandler.h"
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
#define SNS_MON_1_Pin GPIO_PIN_0
#define SNS_MON_1_GPIO_Port GPIOC
#define SNS_MON_2_Pin GPIO_PIN_1
#define SNS_MON_2_GPIO_Port GPIOC
#define SNS_MON_3_Pin GPIO_PIN_2
#define SNS_MON_3_GPIO_Port GPIOC
#define SNS_MON_4_Pin GPIO_PIN_3
#define SNS_MON_4_GPIO_Port GPIOC
#define SNS_MON_5_Pin GPIO_PIN_0
#define SNS_MON_5_GPIO_Port GPIOA
#define Sensor_Filtered_1_Pin GPIO_PIN_1
#define Sensor_Filtered_1_GPIO_Port GPIOA
#define Sensor_Filtered_2_Pin GPIO_PIN_2
#define Sensor_Filtered_2_GPIO_Port GPIOA
#define Sensor_Filtered_3_Pin GPIO_PIN_3
#define Sensor_Filtered_3_GPIO_Port GPIOA
#define Sensor_Filtered_4_Pin GPIO_PIN_4
#define Sensor_Filtered_4_GPIO_Port GPIOA
#define Sensor_Filtered_5_Pin GPIO_PIN_5
#define Sensor_Filtered_5_GPIO_Port GPIOA
#define WS_Sensors_1_Pin GPIO_PIN_6
#define WS_Sensors_1_GPIO_Port GPIOA
#define WS_Sensors_2_Pin GPIO_PIN_7
#define WS_Sensors_2_GPIO_Port GPIOA
#define BTN_HV_SNS_Pin GPIO_PIN_4
#define BTN_HV_SNS_GPIO_Port GPIOC
#define BTN_EM_SNS_Pin GPIO_PIN_5
#define BTN_EM_SNS_GPIO_Port GPIOC
#define BTN_TC_SNS_Pin GPIO_PIN_0
#define BTN_TC_SNS_GPIO_Port GPIOB
#define ADC_V_GLV_Pin GPIO_PIN_1
#define ADC_V_GLV_GPIO_Port GPIOB
#define BTN_REGEN_SNS_Pin GPIO_PIN_2
#define BTN_REGEN_SNS_GPIO_Port GPIOB
#define BTN_COOLING_SNS_Pin GPIO_PIN_7
#define BTN_COOLING_SNS_GPIO_Port GPIOE
#define BTN_ENDUR_SNS_Pin GPIO_PIN_8
#define BTN_ENDUR_SNS_GPIO_Port GPIOE
#define WS_Sensors_3_Pin GPIO_PIN_9
#define WS_Sensors_3_GPIO_Port GPIOE
#define WS_Sensors_4_Pin GPIO_PIN_11
#define WS_Sensors_4_GPIO_Port GPIOE
#define ST_AMS_LAMP_Pin GPIO_PIN_12
#define ST_AMS_LAMP_GPIO_Port GPIOE
#define ST_IMD_LAMP_Pin GPIO_PIN_13
#define ST_IMD_LAMP_GPIO_Port GPIOE
#define ST_BUZ1_Pin GPIO_PIN_14
#define ST_BUZ1_GPIO_Port GPIOE
#define ST_BUZ2_Pin GPIO_PIN_15
#define ST_BUZ2_GPIO_Port GPIOE
#define ST_WS_F_Pin GPIO_PIN_10
#define ST_WS_F_GPIO_Port GPIOB
#define ST_WS_R_Pin GPIO_PIN_11
#define ST_WS_R_GPIO_Port GPIOB
#define PI_EN_Pin GPIO_PIN_12
#define PI_EN_GPIO_Port GPIOB
#define LED_IMD_EN_Pin GPIO_PIN_8
#define LED_IMD_EN_GPIO_Port GPIOD
#define LED_AMS_EN_Pin GPIO_PIN_9
#define LED_AMS_EN_GPIO_Port GPIOD
#define PG_5V_Pin GPIO_PIN_12
#define PG_5V_GPIO_Port GPIOD
#define DASH_FAULT_N_Pin GPIO_PIN_13
#define DASH_FAULT_N_GPIO_Port GPIOD
#define BUZZER_EN_Pin GPIO_PIN_14
#define BUZZER_EN_GPIO_Port GPIOD
#define PI_PGOOD_MCU_Pin GPIO_PIN_15
#define PI_PGOOD_MCU_GPIO_Port GPIOD
#define BTN_HV_EN_Pin GPIO_PIN_6
#define BTN_HV_EN_GPIO_Port GPIOC
#define BTN_EM_EN_Pin GPIO_PIN_7
#define BTN_EM_EN_GPIO_Port GPIOC
#define BTN_TC_EN_Pin GPIO_PIN_8
#define BTN_TC_EN_GPIO_Port GPIOC
#define BTN_ENDUR_EN_Pin GPIO_PIN_9
#define BTN_ENDUR_EN_GPIO_Port GPIOC
#define BTN_REGEN_EN_Pin GPIO_PIN_8
#define BTN_REGEN_EN_GPIO_Port GPIOA
#define UART_MCU2PI_Pin GPIO_PIN_9
#define UART_MCU2PI_GPIO_Port GPIOA
#define UART_PI2MCU_Pin GPIO_PIN_10
#define UART_PI2MCU_GPIO_Port GPIOA
#define UART_MCU2DBG_Pin GPIO_PIN_10
#define UART_MCU2DBG_GPIO_Port GPIOC
#define UART_DBG2MCU_Pin GPIO_PIN_11
#define UART_DBG2MCU_GPIO_Port GPIOC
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
#define CAN_RX_Pin GPIO_PIN_3
#define CAN_RX_GPIO_Port GPIOB
#define CAN_TX_Pin GPIO_PIN_4
#define CAN_TX_GPIO_Port GPIOB
#define EEPROM_SCL_Pin GPIO_PIN_8
#define EEPROM_SCL_GPIO_Port GPIOB
#define EEPROM_SDA_Pin GPIO_PIN_9
#define EEPROM_SDA_GPIO_Port GPIOB
/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */

/************************ (C) COPYRIGHT STMicroelectronics *****END OF FILE****/
