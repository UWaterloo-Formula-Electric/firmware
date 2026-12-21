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

/*
 * TDK R/T characteristic 8016, R(T)/R25 every 5 C from -55 C to 155 C. Copied from the R/T table in TDK's data sheet
 * "NTC thermistors for temperature measurement, miniature sensors with bendable wires, B57861S" (S861 series).
 * pdu/Test/ntcTest.c checks every entry against the data sheet's own B25/100 and temperature coefficients.
 */
static const float TDK_8016_RATIO[] = {
    96.3f,    67.01f,   47.17f,   33.65f,   24.26f,   17.7f,    13.04f,   9.707f,   7.293f,   5.533f,   // -55 .. -10
    4.232f,   3.265f,   2.539f,   1.99f,    1.571f,   1.249f,   1.0f,     0.8057f,  0.6531f,  0.5327f,  //  -5 ..  40
    0.4369f,  0.3603f,  0.2986f,  0.2488f,  0.2083f,  0.1752f,  0.1481f,  0.1258f,  0.1072f,  0.09177f, //  45 ..  90
    0.07885f, 0.068f,   0.05886f, 0.05112f, 0.04454f, 0.03893f, 0.03417f, 0.03009f, 0.02654f, 0.02348f, //  95 .. 140
    0.02083f, 0.01853f, 0.01653f                                                                        // 145 .. 155
};

const NtcRtTable_t NTC_RT_TDK_8016 = {
    -55.0f, 5.0f, (uint8_t)(sizeof(TDK_8016_RATIO) / sizeof(TDK_8016_RATIO[0])), TDK_8016_RATIO
};

// Temperature for a resistance ratio R/R25 from an R/T table. Outside the table the end temperature is returned
// (a broken sensor is caught by the open and short limits long before that).
static float tableLookup(const NtcRtTable_t *table, float ratio)
{
    uint32_t last = (uint32_t)table->count - 1U;

    if (ratio >= table->ratio[0])
    {
        return table->firstTempC;
    }
    if (ratio <= table->ratio[last])
    {
        return table->firstTempC + ((float)last * table->stepC);
    }

    // Entry i is the last one whose resistance is still above the measured one
    uint32_t i = 0U;
    while ((i < (last - 1U)) && (ratio < table->ratio[i + 1U]))
    {
        i++;
    }

    // ln(R) is close to a straight line in T over one step (under 0.03 C off for a 5 C step)
    float span = logf(table->ratio[i] / table->ratio[i + 1U]);
    float frac = logf(table->ratio[i] / ratio) / span;
    return table->firstTempC + (((float)i + frac) * table->stepC);
}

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

    if (cfg->table != NULL)
    {
        *tempC = tableLookup(cfg->table, ohms / cfg->r0Ohm);
        return NTC_OK;
    }

    // Beta equation: 1/T = 1/T0 + ln(R/R0)/B
    float invTempK = (1.0f / NTC_REF_TEMP_K) + (logf(ohms / cfg->r0Ohm) / cfg->beta);
    *tempC = (1.0f / invTempK) - 273.15f;
    return NTC_OK;
}

bool ntcColdReadingPlausible(float tempC, float checkBelowC, bool haveReference, float referenceMinC, float maxBelowC)
{
    if (tempC >= checkBelowC)
    {
        return true;
    }
    return haveReference && (tempC >= (referenceMinC - maxBelowC));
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
