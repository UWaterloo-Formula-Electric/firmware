#ifndef COIL_MONITOR_H
#define COIL_MONITOR_H

/**
 * Check both contactor coil currents against what the contactors were told to do. Call every CONTACTOR_SENSE_PERIOD
 */
void checkContactorCoils(float posAmps, float negAmps);

#endif
