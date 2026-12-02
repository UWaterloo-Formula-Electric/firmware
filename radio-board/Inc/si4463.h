#ifndef SI4463_H
#define SI4463_H

#include <stdint.h>
#include "stm32l4xx_hal.h"

/* ---- Command bytes (AN625) ---- */
// TODO: one #define per command, with its AN625 page number

/* ---- Timing (datasheet) ---- */
// TODO: SDN high time, boot wait (Table 9), CTS timeout

/* ---- Return codes ---- */
// TODO: enum for OK / CTS timeout / bad reply / ...

/* ---- Hardware config ---- */
// TODO: struct holding SPI handle + CS/SDN pins

/* ---- API ---- */
// TODO: reset, send command, wait for CTS, read reply, get part info

#endif /* SI4463_H */
