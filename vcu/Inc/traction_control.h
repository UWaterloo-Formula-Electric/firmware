#ifndef TRACTION_CONTROL_H
#define TRACTION_CONTROL_H
#include <stdbool.h>

void toggle_TC(void);
void disable_TC(void);
bool is_TC_enabled(void);
extern float tc_kP;
extern float tc_kI;
extern float tc_kD;
extern float desired_slip;
#endif
