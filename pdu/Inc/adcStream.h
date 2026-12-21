/**
 *******************************************************************************
 * @file    adcStream.h
 * @date    Dec 2026
 * @brief   An ADC that free runs into a circular DMA buffer, and is started again if it ever stops.
 *
 * Both ADCs of the 2027 PDU are run this way (ADC1: bus measurements in lvMeasure.c, ADC3: load current sense in
 * loadSensor.c). The owner configures the ADC (software start, continuous), fills in an AdcStream_t and calls
 * adcStreamStart() once. After that it calls adcStreamService() every time it is about to read the buffer:
 *
 *      if (adcStreamService(&stream, &restarted)) { the buffer holds fresh samples }
 *
 * What this takes care of:
 *   - The DMA "half transfer" and "transfer complete" interrupts are switched off. With a free running ADC the HAL
 *     took them tens of thousands of times a second (ADC3: about 260,000) to call a callback that does nothing.
 *     The buffer is simply read when it is needed.
 *   - An ADC overrun or a DMA transfer error stops the conversions for good (reference manual: the ADC and the DMA
 *     have to be set up again). Those two interrupts stay on, and the stream is restarted from the owner's task.
 *   - A stream that has stopped without raising an error is noticed because the DMA write position stops moving.
 *******************************************************************************
 */
#ifndef ADC_STREAM_H_
#define ADC_STREAM_H_

#include <stdbool.h>
#include <stdint.h>
#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"

/* At most one restart attempt per stream in this time */
#define ADC_STREAM_RESTART_GAP_MS   100U

typedef struct {
    /* Filled in by the owner before adcStreamStart() */
    ADC_HandleTypeDef *hadc;
    void *buffer;               // DMA destination. Element size must match the DMA stream (ADC1: 32 bit, ADC3: 16 bit)
    uint32_t length;            // number of samples in the buffer
    uint32_t settleMs;          // after a (re)start: how long until the whole buffer has been written once
    uint32_t stallLimit;        // calls of adcStreamService() in a row without the DMA moving before it is restarted

    /* Owned by adcStream.c */
    volatile bool error;        // set in the ADC / DMA interrupt
    bool running;
    bool settled;
    TickType_t startTick;
    TickType_t lastRestartTick;
    uint32_t lastPosition;
    uint32_t stallCount;
    uint32_t restarts;          // since boot
} AdcStream_t;

/*
 * First start. Task context (the scheduler must be running). Returns false if the ADC or its DMA did not start:
 * adcStreamService() then keeps trying.
 */
bool adcStreamStart(AdcStream_t *stream);

/*
 * Call before every read of the buffer. Restarts the stream if it has stopped (*restarted is set to true when it
 * has just done so, it may be NULL). Returns true when the buffer holds fresh samples.
 */
bool adcStreamService(AdcStream_t *stream, bool *restarted);

#endif /* ADC_STREAM_H_ */
