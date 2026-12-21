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

// R/T table of a thermistor curve: R(T)/R25 at equally spaced temperatures, coldest first. A part whose curve is
// known is converted with its table instead of the B equation, which is only exact at its two reference temperatures.
typedef struct {
    float firstTempC;       // temperature of ratio[0]
    float stepC;            // spacing of the entries
    uint8_t count;          // number of entries, at least 2
    const float *ratio;     // R(T)/R25, falling
} NtcRtTable_t;

typedef struct {
    float rPullupOhm;       // pull-up to VREF+ (ratiometric with the ADC)
    float r0Ohm;            // resistance at 25 C
    float beta;             // B constant in K
    const NtcRtTable_t *table;  // NULL: use the B equation. Otherwise this table is used and beta is not
} NtcCfg_t;

typedef struct {
    float value;
    bool seeded;
} NtcFilter_t;

// TDK R/T characteristic 8016 (B25/100 = 3988 K), -55 C to 155 C. The curve of the B57861S0103 pack thermistor
extern const NtcRtTable_t NTC_RT_TDK_8016;

NtcStatus_t ntcCountsToOhms(const NtcCfg_t *cfg, uint16_t counts, float *ohms);
NtcStatus_t ntcCountsToTemp(const NtcCfg_t *cfg, uint16_t counts, float *tempC);

// A thermistor on a pull-up reads "very cold" when it is unplugged, and leakage on its input can keep that reading
// under NTC_OPEN_COUNTS, where it passes for a real temperature. So a reading below checkBelowC is only believed
// while it is no more than maxBelowC colder than the coldest other sensor nearby (referenceMinC). With nothing to
// compare it with (haveReference false) it is not believed. Readings at or above checkBelowC are always believed.
bool ntcColdReadingPlausible(float tempC, float checkBelowC, bool haveReference, float referenceMinC, float maxBelowC);

float ntcFilterUpdate(NtcFilter_t *filter, float sample);
void ntcFilterReset(NtcFilter_t *filter);

#endif /* NTC_H_ */
