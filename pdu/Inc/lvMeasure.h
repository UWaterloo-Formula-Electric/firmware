#ifndef LV_MEASURE_H
#define LV_MEASURE_H

#include <stdint.h>

/*
 * !!IMPORTANT!!
 * These are numbered to match which ADC channel they are connected to, don't
 * change the order or add channels unless you know what you're doing!!
 */

/* This enum is for the sense lines on ADC1, in the order of the ADC1 scan ranks */
typedef enum PDU_ADC1_Channels_t {
    V_Bus_Channel,              // ADC Channel 0
    V_DCDC_Channel,             // ADC Channel 1
    V_Lipo_Channel,             // ADC Channel 2
    I_DCDC_Channel,             // ADC Channel 4
    I_Lipo_Channel,             // ADC Channel 5
    IMon_DCDC_Channel,          // ADC Channel 6
    IMon_Lipo_Channel,          // ADC Channel 7
    NTC_FET_D_Channel,          // ADC Channel 11
    NTC_FET_B_Channel,          // ADC Channel 12
    NTC_Charger_Channel,        // ADC Channel 13
    Lipo_Therm_Channel,         // ADC Channel 15
    NUM_ADC1_CHANNELS           // Total = 11
} PDU_ADC1_Channels_t;

typedef struct {
    float V_Bus_Channel_V;
    float V_DCDC_Channel_V;
    float V_Lipo_Channel_V;
    float I_DCDC_Channel_A;
    float I_Lipo_Channel_A;
    float IMon_DCDC_Channel_A;
    float IMon_Lipo_Channel_A;
    float NTC_FET_D_Channel_C;
    float NTC_FET_B_Channel_C;
    float NTC_Charger_Channel_C;
    float Lipo_Therm_Channel_C;
    float I_Main_A;             // total LV bus current, sum of both power paths
} busMeas_t;

// This union allows us to print out the data easily
typedef union {
    busMeas_t meas_s;
    float busMeas_a[NUM_ADC1_CHANNELS];
} busMeas_u;

extern busMeas_u busResults;
extern volatile uint32_t ADC1_Buffer[NUM_ADC1_CHANNELS];
extern const char *diagnosticChannelNames[NUM_ADC1_CHANNELS];

#define SENSOR_READ_PERIOD_MS 500
#define PDU_CURRENT_PUBLISH_PERIOD_MS 1000
#define PDU_POWER_STATES_PUBLISH_PERIOD_MS 5000
#define PDU_FUSE_STATUS_PUBLISH_PERIOD_MS 10000
#define PDU_PUBLISH_PERIOD_MS 1000

// Low voltage Cuttoff
#define LOW_VOLTAGE_LIMIT_VOLTS //Not sure if needed tbh

// LiPo path current warning, F401 on LIPO_IN is 10A, so at 8A, we are at 80% of the max current, can probably warn.
#define LIPO_MAX_CURRENT_AMPS 8.0f

// TODO: verify this. What's the current draw at LV?
#define MIN_BUS_CURRENT 1.0f

// Todo: verify these values from the schematic
#define ADC1_TO_VOLTS_DIVIDER   100.9103             // 1 / ((3.3/4096.0) / (10/(113+10)))  2027 divider 113k/10k
#define ADC1_TO_AMPS_DIVIDER    31.0303             // 1 / ((3.3/4096.0) / (0.0005 * 50))  2027 INA190A2 gain 50 on 500uOhm shunt
#define ADC1_CURRENT_ZERO_COUNTS 0.0f               // INA190 REF is GND so zero current reads about 0. TODO: measure on the 2027 board

 // #define MOCK_ADC_READINGS

float readCurrent(PDU_ADC1_Channels_t channel);
float readVoltage(PDU_ADC1_Channels_t channel);
uint16_t lvGetAdcRaw(PDU_ADC1_Channels_t channel);

void printRawADCVals(void);

#endif /* end of include guard: LV_MEASURE_H */
