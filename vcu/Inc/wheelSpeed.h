#ifndef WHEEL_SPEED_H
#define WHEEL_SPEED_H

// Set to 1 once all 4 sampleWheelSpeedXX functions are implemented. Until then they return 0, so no wheel speeds
// are sent over CAN (WheelSpeedKPH, RearWheelSpeedRADS) and traction control never limits torque
#define WHEEL_SPEED_SAMPLING_READY 0

// Wheel speeds in rad/s
typedef struct {
    float FL;
    float FR;
    float RL;
    float RR;
} WheelSpeeds_t;

// Copies the latest speed of all 4 wheels, always from the same sample. Call from tasks only, not interrupts
void getWheelSpeeds(WheelSpeeds_t *speedsOut);

#endif // WHEEL_SPEED_H
