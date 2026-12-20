#include "bsp.h"
#include "charger.h"
#include "controlStateMachine.h"
#include "chargerI2c.h"
#include "debug.h"
#include "FreeRTOS.h"
#include "lvMeasure.h"
#include "state_machine.h"
#include "task.h"
#include "watchdog.h"

static volatile chargerState_t stableState = CHARGE_DISABLED;
static volatile bool chargerAvailable = false;
// Fault latch: once set, CE stays off (power cycle clears it tho)
static volatile bool faultLatched = false;


//verifying youre talking to the right chip
bqCommStatus_t chargerVerifyChip(uint8_t *data){
    if (data == NULL){
        return CHARGER_INVALID_ARG; //invalid pointer
    }
    HAL_StatusTypeDef status = chargerReadRegister(BQ_PART_INFO_REG, data);

    if (status != HAL_OK){
        return CHARGER_BUS_ERROR; // I2C read failed
    }

    uint8_t partInfoData = chargerDecodePartNumber(*data);

    if (partInfoData != BQ_PART_NUMBER_EXPECTED){
        return CHARGER_WRONG_CHIP; // wrong chip ID read, mark the charger as unavailalbe, disable charging
    }
    return CHARGER_OK;   
}  

uint8_t chargerDecodeRevision(uint8_t data){ //pass by val since its small and we don't want to worry abotu null ptrs
    return (data & BQ_DEV_REV_MASK) >> BQ_DEV_REV_SHIFT; // shift and mask to get revision number
}

uint8_t chargerDecodePartNumber(uint8_t data){
    return (data & BQ_PART_NUM_MASK) >> BQ_PART_NUM_SHIFT; // shift and mask to get part number
}

chargerState_t chargerGetState(uint8_t stat1Level, uint8_t stat2Level){
    if (!stat1Level && stat2Level){
        return CHARGE_IN_PROGRESS;
    }
    else if (stat1Level && !stat2Level){
        return CHARGE_DONE;
    }
    else if (!stat1Level && !stat2Level){
        return CHARGE_FAULT;
    }
    else{
        return CHARGE_DISABLED;
    }
}

// debounced charger state for other tasks to read
chargerState_t chargerGetStableState(void){
    if (!chargerAvailable || faultLatched){
        return CHARGE_FAULT;
    }
    return stableState;
}

// lets other tasks know if the charger state can be trusted (chip passed verification at startup)
bool chargerIsHealthy(void){
    return chargerAvailable;
}

// read one 16 bit register and compare only the bits in mask
static bqCommStatus_t chargerCheckReg16(uint8_t reg, uint16_t expected, uint16_t mask){
    uint16_t actual = 0;
    if (chargerRead16BitRegister(reg, &actual) != HAL_OK){
        return CHARGER_BUS_ERROR;
    }
    if ((actual & mask) != (expected & mask)){
        ERROR_PRINT("Charger config mismatch reg 0x%02X: expected 0x%04X, read 0x%04X\n",
            reg, expected & mask, actual & mask);
        return CHARGER_VERIFY_MISMATCH;
    }
    return CHARGER_OK;
}

// 8 bit version of the above
static bqCommStatus_t chargerCheckReg8(uint8_t reg, uint8_t expected, uint8_t mask){
    uint8_t actual = 0;
    if (chargerReadRegister(reg, &actual) != HAL_OK){
        return CHARGER_BUS_ERROR;
    }
    if ((actual & mask) != (expected & mask)){
        ERROR_PRINT("Charger config mismatch reg 0x%02X: expected 0x%02X, read 0x%02X\n",
            reg, expected & mask, actual & mask);
        return CHARGER_VERIFY_MISMATCH;
    }
    return CHARGER_OK;
}

bqCommStatus_t chargerVerifyConfig(void){
    bqCommStatus_t status;
    if ((status = chargerCheckReg16(BQ_CHARGE_VOLTAGE_LIMIT_REG, BQ_VFB_MV_TO_REG(CHARGER_VFB_MV), BQ_VFB_REG_MASK)) != CHARGER_OK){
        return status;
    }
    if ((status = chargerCheckReg16(BQ_CHARGE_CURRENT_LIMIT_REG, BQ_CURRENT_MA_TO_REG(CHARGER_ICHG_MA), BQ_ICHG_REG_MASK)) != CHARGER_OK){
        return status;
    }
    if ((status = chargerCheckReg16(BQ_TERM_CURRENT_LIMIT_REG, BQ_CURRENT_MA_TO_REG(CHARGER_ITERM_MA), BQ_ITERM_MASK)) != CHARGER_OK){
        return status;
    }
    if ((status = chargerCheckReg8(BQ_CONTROL_REG, CHARGER_VRECHG_SETTING, BQ_VRECHG_MASK)) != CHARGER_OK){
        return status;
    }
    // ADC on (bit 7) and continuous (bit 6 = 0)
    if ((status = chargerCheckReg8(BQ_ADC_CONTROL_REG, BQ_ADC_EN_MASK, BQ_ADC_EN_MASK | BQ_ADC_RATE_MASK)) != CHARGER_OK){
        return status;
    }
    // PFM off (bit 5 = 0)
    if ((status = chargerCheckReg8(BQ_POWER_PATH_REG, 0, BQ_EN_PFM_MASK)) != CHARGER_OK){
        return status;
    }
    return CHARGER_OK;
}

bqCommStatus_t chargerApplyConfig(void){
    if (chargerWrite16BitRegister(BQ_CHARGE_VOLTAGE_LIMIT_REG, BQ_VFB_MV_TO_REG(CHARGER_VFB_MV)) != HAL_OK){
        return CHARGER_BUS_ERROR;
    }
    if (chargerWrite16BitRegister(BQ_CHARGE_CURRENT_LIMIT_REG, BQ_CURRENT_MA_TO_REG(CHARGER_ICHG_MA)) != HAL_OK){
        return CHARGER_BUS_ERROR;
    }
    if (chargerWrite16BitRegister(BQ_TERM_CURRENT_LIMIT_REG, BQ_CURRENT_MA_TO_REG(CHARGER_ITERM_MA)) != HAL_OK){
        return CHARGER_BUS_ERROR;
    }
    // read modify write: 0x17 also holds WD_RST, DIS_CE_PIN and EN_CHG, which must not change here
    if (chargerModifyBits(BQ_CONTROL_REG, BQ_VRECHG_MASK, CHARGER_VRECHG_SETTING) != HAL_OK){
        return CHARGER_BUS_ERROR;
    }
    // ADC on in continuous mode, the default one shot mode stops after a single conversion
    if (chargerModifyBits(BQ_ADC_CONTROL_REG, BQ_ADC_EN_MASK | BQ_ADC_RATE_MASK, BQ_ADC_EN_MASK) != HAL_OK){
        return CHARGER_BUS_ERROR;
    }
    // PFM off: datasheet 6.3.3.4 recommends EN_PFM = 0 when ITERM < 2 A (ours is 250 mA)
    if (chargerModifyBits(BQ_POWER_PATH_REG, BQ_EN_PFM_MASK, 0) != HAL_OK){
        return CHARGER_BUS_ERROR;
    }
    return chargerVerifyConfig();
}
// latest decoded poll, written only by chargerTask after every read in the poll succeeded
static chargerData_t chargerData = {0};

// raw register values in, units out
void chargerDecode(uint16_t vBatRaw, uint16_t iBatRaw, uint8_t stat1,
                   uint8_t faultStat, uint8_t faultFlag, chargerData_t *out){
    out->vBat_mV     = (uint32_t)vBatRaw * BQ_VBAT_ADC_STEP_MV;
    out->iBat_mA     = (int32_t)(int16_t)iBatRaw * BQ_IBAT_ADC_STEP_MA; // sign first, then scale
    out->cycleStatus = (chargerCycleStatus_t)(stat1 & BQ_CHARGE_STAT_MASK);
    out->faultStatus = faultStat;
    out->faultFlags  = faultFlag;
}

static bool chargerTempWatch(uint32_t lipoThermReading){
    // voltage increases as temperature decreases, so the lower limit is the upper bound and vice versa
    return (lipoThermReading <= CHARGER_LOWER_TEMP_LIM && lipoThermReading >= CHARGER_UPPER_TEMP_LIM);
}

static bool chargerVoltageWatch(uint32_t vBatReading){
    return (vBatReading <= CHARGER_V_LIM);
}

void chargerTask(void const *argument){
    // verify once at startup: if the chip is missing or wrong, never poll it and never enable CE
    uint8_t chargerPartData = 0;
    chargerAvailable = (chargerVerifyChip(&chargerPartData) == CHARGER_OK);
    if (!chargerAvailable){
        ERROR_PRINT("Charger verify failed (part info 0x%02X), charging stays disabled\n", chargerPartData);
    }

    // limits and ADC must be in place before CE is ever enabled
    bool configOk = chargerAvailable && (chargerApplyConfig() == CHARGER_OK);
    if (chargerAvailable && !configOk){
        ERROR_PRINT("Charger config failed, charging stays disabled until it succeeds\n");
    }

    if (registerTaskToWatch(CHARGER_TASK_ID, 2*CHARGER_TASK_PERIOD_MS, false, NULL) != HAL_OK){
        ERROR_PRINT("Failed to register charger task with watch dog!\n");
        Error_Handler();
    }
    TickType_t xLastWakeTime = xTaskGetTickCount();

    // STAT debounce: accept a new state only after CHARGER_STAT_DEBOUNCE_COUNT matching samples in a row
    // Starts as DISABLED bc CE is driven low (charging off) at GPIO init
    chargerState_t candidateState = CHARGE_DISABLED;
    uint8_t candidateCount = 0;

    /* PG debounce starts as not good, so CE stays off until input is confirmed good.
    Not good = input absent, under ACUV or over ACOV, alert and keep CE off, self clears when good again.
    By design this also alerts on every normal HV shutdown (no CAN so a commanded DCDC off
    can't be told apart) only an alert while driving is meaningful */
    bool pgGood = false;
    bool tempOk = true; //gets updated every change, if it changes to false, we'll know
    uint8_t vBatOverCount = 0; // readings in a row above CHARGER_V_LIM, latches at CHARGER_STAT_DEBOUNCE_COUNT
    TickType_t pgGoodSinceTick = 0; // tick when PG last went good, CE waits CHARGER_PG_GRACE_MS from here
    uint8_t pgChangeCount = 0;
    uint8_t pollCount = 0;
    uint8_t faultStatData = 0, faultFlagData = 0, stat1Data = 0, stat2Data = 0;
    uint16_t vBatData = 0, iBatData = 0, tsData = 0;

    while (1){
        uint32_t lipoThermReading = ADC1_Buffer[Lipo_Therm_Channel];
        uint32_t vBatReading = ADC1_Buffer[V_Lipo_Channel];
        bool tempSample = chargerTempWatch(lipoThermReading);
        bool vBatStatus = chargerVoltageWatch(vBatReading);
        if (tempSample != tempOk){
            tempOk = tempSample;
            if (!tempOk){
                ERROR_PRINT("Charger temperature out of range, charging disabled\n");
            }
        }

        // battery overvoltage latches: once charging stops the voltage relaxes on its own, so
        // self-clearing would loop charge/stop on a failed charger. 3 readings in a row so one
        // noise spike can't latch it until power cycle
        if (vBatStatus){
            vBatOverCount = 0;
        }
        else if (!faultLatched && ++vBatOverCount >= CHARGER_STAT_DEBOUNCE_COUNT){
            faultLatched = true;
            ERROR_PRINT("LiPo overvoltage (reading %lu > %d), charging latched off until power cycle\n",
                        vBatReading, CHARGER_V_LIM);
        }
        // check on the lockout: main control (higher priority) could
        // lock between the check and the pin write. No I2C, only a GPIO write
        taskENTER_CRITICAL();
        if (configOk && pgGood && !faultLatched && tempOk && !chargerIsLockedOut()
            && (xTaskGetTickCount() - pgGoodSinceTick >= pdMS_TO_TICKS(CHARGER_PG_GRACE_MS)))
        {
            CHARGE_ENABLE_ON;
        }
        else{
            CHARGE_ENABLE_OFF;
        }
        taskEXIT_CRITICAL();

        uint8_t chgStat1Level = (READ_CHARGE_STAT_1 == GPIO_PIN_SET);
        uint8_t chgStat2Level = (READ_CHARGE_STAT_2 == GPIO_PIN_SET);
        chargerState_t sample = chargerGetState(chgStat1Level, chgStat2Level);

        if (sample == stableState){
            candidateCount = 0; // nothing changing, drop any half counted candidate
        }
        else if (sample == candidateState){
            candidateCount++;
            if (candidateCount >= CHARGER_STAT_DEBOUNCE_COUNT){
                stableState = sample; // confirmed, the chip really changed state
                candidateCount = 0;
                DEBUG_PRINT("Charger state changed to %d\n", stableState);
            }
        }
        else{
            candidateState = sample; // new candidate, start counting
            candidateCount = 1;
        }

        bool pgSample = (READ_CHARGE_PG_N == GPIO_PIN_RESET); //low means PG
        if (pgSample == pgGood){
            pgChangeCount = 0; //nothing changed, drop
        }

        else if (++pgChangeCount >= CHARGER_STAT_DEBOUNCE_COUNT){
            pgGood = pgSample;  // can accept this sample as new state since its been stable
            pgChangeCount = 0;
            if (!pgGood){
                ERROR_PRINT("Charger input power bad (PG not good), CE off\n");
            }
            else{
                DEBUG_PRINT("Charger input power good\n");
                pgGoodSinceTick = xTaskGetTickCount();
            }
        }

        if (chargerAvailable && pollCount == 0){
            bool pollOk = true;
            // value must be pre-shifted: pass the mask so bit 5 (WD_RST) is set
            if (chargerModifyBits(BQ_CONTROL_REG, BQ_WATCHDOG_RESET_MASK, BQ_WATCHDOG_RESET_MASK) != HAL_OK){
                ERROR_PRINT("Failed to reset BQ watchdog!\n");
                pollOk = false;
            }
            if (chargerReadRegister(BQ_FAULT_STAT_REG, &faultStatData) != HAL_OK){
                ERROR_PRINT("Failed to read fault status register!\n");
                pollOk = false;
            }
            // flags catch faults that came and went between 5 s polls (the chip retries IBAT_OCP after 1 s,
            // so the live status would usually read clear). Reading clears them: nothing else may read 0x27.
            if (chargerReadRegister(BQ_FAULT_FLAG_REG, &faultFlagData) != HAL_OK){
                ERROR_PRINT("Failed to read fault flag register!\n");
                pollOk = false;
            }
            else if (!faultLatched && ((faultStatData | faultFlagData) & BQ_FAULT_LATCH_MASK)){
                faultLatched = true;
                CHARGE_ENABLE_OFF; // turning off is always safe, no lockout race to guard
                ERROR_PRINT("Charger fault latched (status 0x%02X, flags 0x%02X), charging disabled until power cycle\n",
                    faultStatData, faultFlagData);
            }
            if (chargerReadRegister(BQ_CHARGE_STAT1_REG, &stat1Data) != HAL_OK){
                ERROR_PRINT("Failed to read charge status 1 register!\n");
                pollOk = false;
            }
            if (chargerReadRegister(BQ_CHARGE_STAT2_REG, &stat2Data) != HAL_OK){
                ERROR_PRINT("Failed to read charge status 2 register!\n");
                pollOk = false;
            }
            if (chargerRead16BitRegister(BQ_VBAT_ADC_REG, &vBatData) != HAL_OK){
                ERROR_PRINT("Failed to read battery voltage register!\n");
                pollOk = false;
            }
            if (chargerRead16BitRegister(BQ_IBAT_ADC_REG, &iBatData) != HAL_OK){
                ERROR_PRINT("Failed to read battery current register!\n");
                pollOk = false;
            }
            if (chargerRead16BitRegister(BQ_TS_ADC_REG, &tsData) != HAL_OK){
                ERROR_PRINT("Failed to read temperature register!\n");
                pollOk = false;
            }
    
            // only print complete, fresh data. Failed read leaves stale data in its variable
            if (pollOk){
                chargerDecode(vBatData, iBatData, stat1Data, faultStatData, faultFlagData, &chargerData);
                chargerData.lastTickCount = xTaskGetTickCount(); // stamped only on a complete poll
                DEBUG_PRINT("Charger: state %d, phase %d, fault 0x%02X, stat2 0x%02X, vbat %lu mV, ibat %ld mA, ts raw %u\n",
                    stableState, chargerData.cycleStatus, chargerData.faultStatus, stat2Data,
                    (unsigned long)chargerData.vBat_mV, (long)chargerData.iBat_mA, tsData);
            }
            else{ //cant confirm limits, so its better to assume something is wrong and disable charging
                configOk = false;
            }

            // re-apply when the BQ watchdog expired (it reset ICHG_REG and ADC_EN), or when
            // the previous apply failed. Only trust WD_STAT if the reads succeeded.
            if (!configOk || (pollOk && (stat1Data & BQ_WD_STAT_MASK))){
                configOk = (chargerApplyConfig() == CHARGER_OK);
                if (!configOk){
                    ERROR_PRINT("Charger config re-apply failed, charging disabled\n");
                }
            }
        }

        pollCount++;
        if (pollCount >= CHARGER_POLL_EVERY_N_LOOPS){
            pollCount = 0;
        }

        watchdogTaskCheckIn(CHARGER_TASK_ID); // every loop: software watchdog timeout is 2 x period
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(CHARGER_TASK_PERIOD_MS));
    }
}
