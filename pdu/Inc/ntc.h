/**
 *******************************************************************************
 * @file    ntc.h
 * @brief   Counts to temperature conversion for the 10k NTC thermistors on the PDU
 *
 *******************************************************************************
 */
#ifndef NTC_H_
#define NTC_H_

#include <stdint.h>
#include <stdbool.h>

#define NTC_ADC_FULL_SCALE      4096.0f
#define NTC_OPEN_COUNTS         4075U       // above this the divider reads > 1.9 MOhm
#define NTC_SHORT_COUNTS        20U         // below this the divider reads < 50 Ohm
#define NTC_FILTER_ALPHA        0.2f
#define NTC_REF_TEMP_K          298.15f     // 25 C

typedef enum {
    NTC_OK,
    NTC_OPEN,
    NTC_SHORT
} NtcStatus_t;

typedef struct {
    float rPullupOhm;       // pull-up to VREF+ (ratiometric with the ADC)
    float r0Ohm;            // resistance at 25 C
    float beta;             // B constant in K
} NtcCfg_t;

typedef struct {
    float value;
    bool seeded;
} NtcFilter_t;

NtcStatus_t ntcCountsToOhms(const NtcCfg_t *cfg, uint16_t counts, float *ohms);
NtcStatus_t ntcCountsToTemp(const NtcCfg_t *cfg, uint16_t counts, float *tempC);
float ntcFilterUpdate(NtcFilter_t *filter, float sample);
void ntcFilterReset(NtcFilter_t *filter);

#endif /* NTC_H_ */
