/**
 *******************************************************************************
 * @file    ntc.c
 * @brief   Counts to temperature conversion for the 10k NTC thermistors on the PDU
 *
 *******************************************************************************
 */

#include "ntc.h"
#include <math.h>
#include <stddef.h>

NtcStatus_t ntcCountsToOhms(const NtcCfg_t *cfg, uint16_t counts, float *ohms)
{
    if (counts > NTC_OPEN_COUNTS)
    {
        return NTC_OPEN;
    }
    if (counts < NTC_SHORT_COUNTS)
    {
        return NTC_SHORT;
    }

    // NTC sits between the ADC pin and GND, pull-up to VREF+
    *ohms = cfg->rPullupOhm * (float)counts / (NTC_ADC_FULL_SCALE - (float)counts);
    return NTC_OK;
}

NtcStatus_t ntcCountsToTemp(const NtcCfg_t *cfg, uint16_t counts, float *tempC)
{
    float ohms = 0.0f;
    NtcStatus_t status = ntcCountsToOhms(cfg, counts, &ohms);
    if (status != NTC_OK)
    {
        return status;
    }

    // Beta equation: 1/T = 1/T0 + ln(R/R0)/B
    float invTempK = (1.0f / NTC_REF_TEMP_K) + (logf(ohms / cfg->r0Ohm) / cfg->beta);
    *tempC = (1.0f / invTempK) - 273.15f;
    return NTC_OK;
}

float ntcFilterUpdate(NtcFilter_t *filter, float sample)
{
    if (!filter->seeded)
    {
        filter->value = sample;
        filter->seeded = true;
    }
    else
    {
        filter->value += NTC_FILTER_ALPHA * (sample - filter->value);
    }
    return filter->value;
}

void ntcFilterReset(NtcFilter_t *filter)
{
    filter->seeded = false;
    filter->value = 0.0f;
}
