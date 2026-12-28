#ifndef TRACTION_CONTROL_H
#define TRACTION_CONTROL_H

void toggle_TC(void);
void disable_TC(void);
extern float tc_kP;
extern float tc_kI;
extern float tc_kD;
extern float desired_slip;
#endif
