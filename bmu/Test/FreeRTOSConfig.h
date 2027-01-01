/* The BMU's own settings, with an assert that reports instead of hanging, and an idle hook that moves the time on */
#ifndef SIM_FREERTOS_CONFIG_H
#define SIM_FREERTOS_CONFIG_H
#define getRunTimeCounterValue sim_unused_declaration
#include_next "FreeRTOSConfig.h"
#undef getRunTimeCounterValue
#include <stdint.h>
#ifndef SIM_CUBE_FREERTOS
uint32_t getRunTimeCounterValue(void); // uint32_t is a plain unsigned int on the PC
#endif
void sim_assert(const char *file, int line, const char *what);
#undef configASSERT
#define configASSERT(x)                                                                                                \
    do {                                                                                                               \
        if ((x) == 0) {                                                                                                \
            sim_assert(__FILE__, __LINE__, #x);                                                                        \
        }                                                                                                              \
    } while (0)
#undef configUSE_IDLE_HOOK
#define configUSE_IDLE_HOOK 1
#endif
