#ifndef TSSI_H
#define TSSI_H

/// Green on, red off
/// Call before RTOS starts
void tssiInit(void);

/// Green off, red flashing (until BMU resets)
/// Only for AMS and IMD faults
void tssiSetFault(void);

#endif
