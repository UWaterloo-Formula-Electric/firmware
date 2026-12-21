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
#define LOW_VOLTAGE_LIMIT_VOLTS 10.0f

// Max LV Bus current
#define LV_MAX_CURRENT_AMPS 30.0f           // Fuse is set 30A

// TODO: We should verify that no channels draw less this when it is on
#define FUSE_BLOWN_MIN_CURRENT_AMPS 0.02

// TODO: verify this. What's the current draw at LV?
#define MIN_BUS_CURRENT 1.0f

// Todo: verify these values from the schematic
#define ADC1_TO_VOLTS_DIVIDER   257.1084024         // 1 / ((3.3/4096.0) / (0.207143))
#define ADC1_TO_AMPS_DIVIDER    49.64848485         // 1 / ((3.3/4096.0)/ (0.0002 * 200)) // TODO: will be changed in REV2

 // #define MOCK_ADC_READINGS

float readCurrent(PDU_ADC1_Channels_t channel);
float readVoltage(PDU_ADC1_Channels_t channel);
uint16_t lvGetAdcRaw(PDU_ADC1_Channels_t channel);

void printRawADCVals(void);

#endif /* end of include guard: LV_MEASURE_H */
