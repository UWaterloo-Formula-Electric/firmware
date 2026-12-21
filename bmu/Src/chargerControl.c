/**
  *****************************************************************************
  * @file    chargerControl.c
  * @author  Richard Matthews
  * @brief   Module containing functions for controlling the battery charger.
  * @details The BMU communicates with the charger over a CAN bus (seperate
  * from the car CAN bus). The BMU sends a message specifying max current and
  * voltage for the charger, and receives feedback messages
  ******************************************************************************
  */

#include "chargerControl.h"
#include "debug.h"
#include "bmu_charger_can.h"
#include "userCan.h"
#include "inttypes.h"
#include <string.h>

ChargerStatus mStatus = {0};

static volatile uint32_t mLastStatusTick = 0;
static volatile bool mStatusReceived = false;

HAL_StatusTypeDef chargerInit()
{
   if (canStart(&CHARGER_CAN_HANDLE) != HAL_OK) {
      ERROR_PRINT("Failed to start charger CAN\n");
   }

   return HAL_OK;
}

HAL_StatusTypeDef sendChargerCommand(float maxVoltage, float maxCurrent, bool startCharging)
{
   uint32_t maxVoltageInt = maxVoltage / 0.1;
   uint32_t maxCurrentInt = maxCurrent / 0.1;

   MaxChargeVoltageHigh = (maxVoltageInt>>8);
   MaxChargeVoltageLow = (maxVoltageInt & 0xFF);

   MaxChargeCurrentHigh = (maxCurrentInt>>8);
   MaxChargeCurrentLow = (maxCurrentInt & 0xFF);

   StartStopCharge = startCharging?0:1;

   return sendCAN_ChargerCommand();
}

void CAN_Msg_ChargeStatus_Callback()
{
   mLastStatusTick = xTaskGetTickCountFromISR();
   mStatusReceived = true;

   uint16_t current = (OutputCurrentHigh<<8) | (OutputCurrentLow & 0xFF);
   uint16_t voltage = (OutputVoltageHigh<<8) | (OutputVoltageLow & 0xFF);

   float currentFloat = current * 0.1;
   float voltageFloat = voltage * 0.1;

   mStatus.current = currentFloat;
   mStatus.voltage = voltageFloat;
   mStatus.HWFail = HardwareFailure;
   mStatus.OverTemp = OverTempActive;
   mStatus.InputVoltageStatus = InputVoltageStatus;
   mStatus.StartingStatus = StartingState;
   mStatus.CommunicationState = CommunicationState;

   if (HardwareFailure || OverTempActive || InputVoltageStatus || StartingState
       || CommunicationState)
   {
      mStatus.OverallState = CHARGER_FAIL;
   } else {
      mStatus.OverallState = CHARGER_OK;
   }

   /*DEBUG_PRINT_ISR("Current %f\n", currentFloat);*/
   /*DEBUG_PRINT_ISR("Voltage %f\n", voltageFloat);*/
   /*DEBUG_PRINT_ISR("HW Fail %u, OverTemp %u, InputVoltageStatus %u\n",*/
                   /*(uint16_t)HardwareFailure,*/
                   /*(uint16_t)OverTempActive, (uint16_t)InputVoltageStatus);*/
   /*DEBUG_PRINT_ISR("StartingState %u, CommunicationState %u\n",*/
                   /*(uint16_t)StartingState, (uint16_t)CommunicationState);*/
   /*DEBUG_PRINT_ISR("\n\n");*/
}

bool chargerStatusEverReceived(void)
{
   return mStatusReceived;
}

uint32_t chargerStatusAgeMs(void)
{
   if (!mStatusReceived) {
      return UINT32_MAX;
   }
   return (xTaskGetTickCount() - mLastStatusTick) * portTICK_PERIOD_MS;
}

// Doesn't print: balanceCharge prints the status once a second, and chargerStatus prints it on request
HAL_StatusTypeDef checkChargerStatus(ChargerStatus *statusOut)
{
   if (statusOut == NULL) {
      ERROR_PRINT("Got null charger status pointer\n");
      return HAL_ERROR;
   }

   memcpy(statusOut, &mStatus, sizeof(ChargerStatus));

   return HAL_OK;
}

