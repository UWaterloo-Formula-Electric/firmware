#ifndef SENSE_H

#define SENSE_H

// Front brake pressure sensor: 0.5 V at 0 psi, 4.5 V at 5000 psi, read through BRAKE_SENSE_DIVIDER_RATIO
#define BRAKE_VOLTS_TO_ADC(volts) ((volts) / BRAKE_SENSE_DIVIDER_RATIO / 3.3f * 4095.0f)
#define BRAKE_ADC_MIN BRAKE_VOLTS_TO_ADC(0.5f)
#define BRAKE_ADC_MAX BRAKE_VOLTS_TO_ADC(4.5f)
#define BRAKE_PSI_MIN 0.0f
#define BRAKE_PSI_MAX 5000.0f

typedef enum {
    BRAKE_HALL_ADC_CHANNEL_HALL = 0U,
    BRAKE_HALL_ADC_CHANNEL_BRAKE,
    BRAKE_HALL_ADC_CHANNEL_NUM,
} BrakeHallAdc_Channel_E;

float getBrakePressurePsi(void);
float getBspdCurrentAmps(void);
float getLvSupplyMinVolts(void);

#endif /* end of include guard: SENSE_H */
