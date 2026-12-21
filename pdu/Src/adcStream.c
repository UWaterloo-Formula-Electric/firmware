/**
 *******************************************************************************
 * @file    adcStream.c
 * @date    Dec 2026
 * @brief   An ADC that free runs into a circular DMA buffer. See adcStream.h.
 *******************************************************************************
 */

#include "adcStream.h"

#define MAX_ADC_STREAMS 2U      // ADC1 and ADC3

// The streams that have been started, so the HAL error callback can find the one that belongs to an ADC
static AdcStream_t *volatile streams[MAX_ADC_STREAMS];

static void registerStream(AdcStream_t *stream)
{
    taskENTER_CRITICAL();
    for (uint32_t i = 0U; i < MAX_ADC_STREAMS; i++)
    {
        if ((streams[i] == stream) || (streams[i] == NULL))
        {
            streams[i] = stream;
            break;
        }
    }
    taskEXIT_CRITICAL();
}

/*
 * ADC overrun or DMA transfer error (weak in the HAL, one callback for every ADC). Interrupt context.
 * Nothing is repaired here: the owner's task restarts the stream the next time it calls adcStreamService().
 */
void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *hadc)
{
    for (uint32_t i = 0U; i < MAX_ADC_STREAMS; i++)
    {
        AdcStream_t *stream = streams[i];
        if ((stream != NULL) && (stream->hadc == hadc))
        {
            stream->error = true;
        }
    }
}

static void stopStream(AdcStream_t *stream)
{
    ADC_HandleTypeDef *hadc = stream->hadc;
    DMA_HandleTypeDef *dma = hadc->DMA_Handle;

    __HAL_UNLOCK(hadc);     // a HAL call that bailed out half way must not block this for ever
    (void)HAL_ADC_Stop_DMA(hadc);
    if (dma->State != HAL_DMA_STATE_READY)
    {
        // The abort timed out or the stream was left in an error state: back to its reset configuration
        (void)HAL_DMA_Init(dma);
    }
    stream->running = false;
    stream->settled = false;
}

static bool startStream(AdcStream_t *stream)
{
    ADC_HandleTypeDef *hadc = stream->hadc;
    DMA_HandleTypeDef *dma = hadc->DMA_Handle;

    stream->error = false;
    stream->settled = false;
    __HAL_UNLOCK(hadc);

    // The DMA and ADC interrupts are masked by the critical section, so the first DMA interrupt cannot be taken
    // before the two that are not wanted have been switched off
    taskENTER_CRITICAL();
    (void)HAL_ADC_Start_DMA(hadc, (uint32_t *)stream->buffer, stream->length);
    dma->Instance->CR &= ~(DMA_IT_TC | DMA_IT_HT | DMA_IT_DME);     // the transfer error interrupt stays on
    dma->Instance->FCR &= ~DMA_IT_FE;
    taskEXIT_CRITICAL();

    // HAL_ADC_Start_DMA() returns HAL_OK whatever happened, so look at what is really running
    stream->running = (dma->State == HAL_DMA_STATE_BUSY) && ((dma->Instance->CR & DMA_SxCR_EN) != 0U) &&
                      ((hadc->Instance->CR2 & ADC_CR2_ADON) != 0U);
    stream->startTick = xTaskGetTickCount();
    stream->lastPosition = __HAL_DMA_GET_COUNTER(dma);
    stream->stallCount = 0U;
    return stream->running;
}

bool adcStreamStart(AdcStream_t *stream)
{
    registerStream(stream);
    stream->restarts = 0U;
    bool started = startStream(stream);
    stream->lastRestartTick = stream->startTick;
    return started;
}

bool adcStreamService(AdcStream_t *stream, bool *restarted)
{
    TickType_t now = xTaskGetTickCount();
    bool stopped = false;

    if (restarted != NULL)
    {
        *restarted = false;
    }

    if (!stream->running || stream->error)
    {
        stopped = true;
    }
    else
    {
        // A converting ADC moves the DMA write position between two calls. It can land on the same position by
        // chance (the buffer is circular), so it takes stallLimit identical readings in a row.
        uint32_t position = __HAL_DMA_GET_COUNTER(stream->hadc->DMA_Handle);
        if (position == stream->lastPosition)
        {
            if (stream->stallCount < stream->stallLimit)
            {
                stream->stallCount++;
            }
            stopped = (stream->stallCount >= stream->stallLimit);
        }
        else
        {
            stream->stallCount = 0U;
        }
        stream->lastPosition = position;
    }

    if (stopped)
    {
        stream->settled = false;
        if ((now - stream->lastRestartTick) >= pdMS_TO_TICKS(ADC_STREAM_RESTART_GAP_MS))
        {
            stream->lastRestartTick = now;
            stopStream(stream);
            (void)startStream(stream);
            stream->restarts++;
            if (restarted != NULL)
            {
                *restarted = true;
            }
        }
        return false;
    }

    if (!stream->settled && ((now - stream->startTick) >= pdMS_TO_TICKS(stream->settleMs)))
    {
        stream->settled = true;
    }
    return stream->settled;
}
