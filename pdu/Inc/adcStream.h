/*
 * Keeps an ADC converting non-stop into a circular DMA buffer, and restarts it if it stops. Without this a stopped ADC
 * goes unnoticed, the buffer just keeps its last values. Used for ADC1 (lvMeasure.c) and ADC3 (loadSensor.c).
 *
 * Call adcStreamStart() once, then adcStreamService() every time before reading the buffer. The ADC has to be set to
 * software start and continuous in CubeMX.
 */
#ifndef ADC_STREAM_H_
#define ADC_STREAM_H_

#include <stdbool.h>
#include <stdint.h>
#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"

#define ADC_STREAM_RESTART_GAP_MS   100     // at most one restart in this time

typedef struct {
    // Set these before adcStreamStart()
    ADC_HandleTypeDef *hadc;
    void *buffer;               // element size has to match the DMA (ADC1: 32 bit, ADC3: 16 bit)
    uint32_t length;            // number of samples in the buffer
    uint32_t settleMs;          // time to fill the whole buffer once after a start
    uint32_t stallLimit;        // calls in a row without the DMA moving before it counts as stopped

    // Only used by adcStream.c
    volatile bool error;        // set from the ADC / DMA interrupt
    bool running;
    bool settled;               // the buffer has been filled since the last start
    TickType_t startTick;
    TickType_t lastRestartTick;
    uint32_t lastPosition;      // where the DMA was writing in the last call
    uint32_t stallCount;
    uint32_t restarts;          // since boot
} AdcStream_t;

bool adcStreamStart(AdcStream_t *stream);   // call from a task. If it returns false, adcStreamService() keeps trying
bool adcStreamService(AdcStream_t *stream, bool *restarted);    // true = the buffer has fresh samples. restarted can be NULL

#endif /* ADC_STREAM_H_ */
