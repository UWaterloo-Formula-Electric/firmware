#ifndef COIL_MONITOR_H
#define COIL_MONITOR_H

#include <stdbool.h>

/// Contactors on car. Sets which coil currents give a warning
#ifndef CONTACTORS_ARE_AEV250
#define CONTACTORS_ARE_AEV250 (1)
#endif

/**
 * Check both contactor coil currents against what the contactors were told to do. Call every CONTACTOR_SENSE_PERIOD
 */
void checkContactorCoils(float posAmps, float negAmps);

/**
 * Tell it that the shutdown loop broke for a moment. AEV250 can pull in again after that with far more current
 */
void coilPowerDipped(void);

/**
 * False if contactors that are told to close have no coil power
 */
bool areClosedCoilsPowered(void);

#endif
