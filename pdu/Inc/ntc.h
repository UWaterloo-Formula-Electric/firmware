/*
 * Converts ADC counts to temperature for the 10k NTC thermistors on the PDU. Only maths, no hardware access.
 * Each thermistor is wired from the ADC pin to GND with a pull-up, so a hotter thermistor reads fewer counts.
 */
#ifndef NTC_H_
#define NTC_H_

#include <stdint.h>
#include <stdbool.h>

#define NTC_ADC_FULL_SCALE      4096.0f
#define NTC_OPEN_COUNTS         4075        // above this is over 1.9 MOhm, so unplugged or broken
#define NTC_SHORT_COUNTS        20          // below this is under 50 Ohm, so shorted
#define NTC_FILTER_ALPHA        0.2f        // how much of each new sample goes into the filtered value
#define NTC_REF_TEMP_K          298.15f     // 25 C

typedef enum {
    NTC_OK,
    NTC_OPEN,
    NTC_SHORT
} NtcStatus_t;

// Datasheet resistance table, more accurate than the beta equation over a wide temperature range
typedef struct {
    float firstTempC;           // temperature of ratio[0]
    float stepC;                // temperature step between entries
    uint8_t count;              // number of entries
    const float *ratio;         // resistance / resistance at 25 C, coldest first
} NtcRtTable_t;

typedef struct {
    float rPullupOhm;
    float r0Ohm;                // resistance at 25 C
    float beta;                 // B constant in K, not used if there is a table
    const NtcRtTable_t *table;  // NULL = use the beta equation
} NtcCfg_t;

typedef struct {
    float value;
    bool seeded;                // false until the first sample
} NtcFilter_t;

extern const NtcRtTable_t NTC_RT_TDK_8016;  // LiPo pack thermistor (TDK B57861S0103F040)

NtcStatus_t ntcCountsToOhms(const NtcCfg_t *cfg, uint16_t counts, float *ohms);
NtcStatus_t ntcCountsToTemp(const NtcCfg_t *cfg, uint16_t counts, float *tempC);

// False if a reading below checkBelowC is more than maxBelowC colder than the reference, or there is no reference
bool ntcColdReadingPlausible(float tempC, float checkBelowC, bool haveReference, float referenceMinC, float maxBelowC);

float ntcFilterUpdate(NtcFilter_t *filter, float sample);
void ntcFilterReset(NtcFilter_t *filter);

#endif /* NTC_H_ */
