/*
 * Converts ADC counts to temperature for the 10k NTC thermistors on the PDU, see ntc.h.
 */
#include "ntc.h"
#include <math.h>
#include <stddef.h>

// Resistance / resistance at 25 C, every 5 C from -55 C to 155 C. From TDK's B57861S datasheet, curve 8016
static const float TDK_8016_RATIO[] = {
    96.3f,    67.01f,   47.17f,   33.65f,   24.26f,   17.7f,    13.04f,   9.707f,   7.293f,   5.533f,   // -55 to -10
    4.232f,   3.265f,   2.539f,   1.99f,    1.571f,   1.249f,   1.0f,     0.8057f,  0.6531f,  0.5327f,  // -5 to 40
    0.4369f,  0.3603f,  0.2986f,  0.2488f,  0.2083f,  0.1752f,  0.1481f,  0.1258f,  0.1072f,  0.09177f, // 45 to 90
    0.07885f, 0.068f,   0.05886f, 0.05112f, 0.04454f, 0.03893f, 0.03417f, 0.03009f, 0.02654f, 0.02348f, // 95 to 140
    0.02083f, 0.01853f, 0.01653f                                                                        // 145 to 155
};

const NtcRtTable_t NTC_RT_TDK_8016 = {
    .firstTempC = -55.0f,
    .stepC = 5.0f,
    .count = sizeof(TDK_8016_RATIO) / sizeof(TDK_8016_RATIO[0]),
    .ratio = TDK_8016_RATIO
};

static float tableLookup(const NtcRtTable_t *table, float ratio)
{
    int last = table->count - 1;

    if (ratio >= table->ratio[0]) {    // colder than the table
        return table->firstTempC;
    }
    if (ratio <= table->ratio[last]) {    // hotter than the table
        return table->firstTempC + (last * table->stepC);
    }

    int i = 0;
    while (ratio < table->ratio[i + 1]) {    // find the two entries the reading is between
        i++;
    }

    // How far it is between the two, using logs because ln(R) is nearly a straight line over 5 C
    float fraction = logf(table->ratio[i] / ratio) / logf(table->ratio[i] / table->ratio[i + 1]);
    return table->firstTempC + ((i + fraction) * table->stepC);
}

NtcStatus_t ntcCountsToOhms(const NtcCfg_t *cfg, uint16_t counts, float *ohms)
{
    if (counts > NTC_OPEN_COUNTS) {    // pulled all the way up, nothing connected
        return NTC_OPEN;
    }
    if (counts < NTC_SHORT_COUNTS) {    // pin is at GND
        return NTC_SHORT;
    }

    *ohms = cfg->rPullupOhm * counts / (NTC_ADC_FULL_SCALE - counts);    // voltage divider
    return NTC_OK;
}

NtcStatus_t ntcCountsToTemp(const NtcCfg_t *cfg, uint16_t counts, float *tempC)
{
    float ohms = 0.0f;
    NtcStatus_t status = ntcCountsToOhms(cfg, counts, &ohms);
    if (status != NTC_OK) {
        return status;
    }

    float ratio = ohms / cfg->r0Ohm;
    if (cfg->table != NULL) {
        *tempC = tableLookup(cfg->table, ratio);
    } else {    // beta equation: 1/T = 1/T0 + ln(R/R0)/B
        *tempC = (1.0f / ((1.0f / NTC_REF_TEMP_K) + (logf(ratio) / cfg->beta))) - 273.15f;
    }
    return NTC_OK;
}

bool ntcColdReadingPlausible(float tempC, float checkBelowC, bool haveReference, float referenceMinC, float maxBelowC)
{
    if (tempC >= checkBelowC) {    // not cold enough to be suspicious
        return true;
    }
    return haveReference && (tempC >= (referenceMinC - maxBelowC));
}

float ntcFilterUpdate(NtcFilter_t *filter, float sample)
{
    if (!filter->seeded) {    // start at the first sample instead of climbing up from 0
        filter->value = sample;
        filter->seeded = true;
    } else {
        filter->value += NTC_FILTER_ALPHA * (sample - filter->value);
    }
    return filter->value;
}

void ntcFilterReset(NtcFilter_t *filter)
{
    filter->seeded = false;
    filter->value = 0.0f;
}
