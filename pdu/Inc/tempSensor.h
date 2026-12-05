/**
 *******************************************************************************
 * @file    tempSensor.h
 * @author	Arham
 * @date    Oct 2024
 *
 *******************************************************************************
 */
#ifndef TEMP_SENSOR_H_
#define TEMP_SENSOR_H_

/*********************************************************************************************************************/
/*-----------------------------------------------------Includes------------------------------------------------------*/
/*********************************************************************************************************************/
#include "stm32f7xx_hal.h"
#include <stdbool.h>

/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/
#define TEMP_SENSOR_TASK_INTERVAL_MS            100U
#define TEMP_SENSOR_CAN_PUBLISH_INTERVAL_MS     5000U
#define TEMP_SENSOR_WARNING_DTC_PERIOD_MS       60000U
#define TEMP_SENSOR_INIT_RETRY_INTERVAL_MS      5000U
#define TEMP_SENSOR_I2C_ERROR_LOG_PERIOD_MS     5000U
#define TEMP_SENSOR_POWERUP_DELAY_MS            25U
#define TEMP_SENSOR_FIRST_CONV_DELAY_MS         70U
#define TEMP_SENSOR_I2C_TIMEOUT_MS              10U
#define TEMP_SENSOR_MAX_CONSECUTIVE_ERRORS      5U

#define TEMP_SENSOR_WARNING_HIGH_C              80.0f
#define TEMP_SENSOR_WARNING_CLEAR_C             75.0f

/* P3T1755DP/Q900Z I2C definitions (A2=0, A1=0, A0=0 -> 7-bit address 0x48) */
#define P3T1755_I2C_ADDR_7BIT                   0x48U
#define P3T1755_I2C_ADDR_HAL                    (P3T1755_I2C_ADDR_7BIT << 1U)

#define P3T1755_REG_TEMP                        0x00U
#define P3T1755_REG_CONF                        0x01U

/* Conf POR default: SD=0 (continuous), TM=0 (comparator), POL=0 (active-low), F=01, R=01 (55 ms) */
#define P3T1755_CONF_DEFAULT                    0x28U
#define P3T1755_TEMP_LSB_C                      0.0625f
#define P3T1755_MIN_TEMP_C                      (-40.0f)
#define P3T1755_MAX_TEMP_C                      125.0f

/*********************************************************************************************************************/
/*------------------------------------------------Function Prototypes------------------------------------------------*/
/*********************************************************************************************************************/
HAL_StatusTypeDef tempSensorInit(void);
HAL_StatusTypeDef tempSensorReadTempC(float *tempC);
bool tempSensorGetReading(float *tempC);

#endif /* TEMP_SENSOR_H_ */