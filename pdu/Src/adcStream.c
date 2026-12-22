/*
 * Keeps an ADC converting non-stop into a circular DMA buffer and restarts it if it stops, see adcStream.h.
 */
#include "adcStream.h"

#define MAX_ADC_STREAMS 2   // ADC1 and ADC3

static AdcStream_t *volatile streams[MAX_ADC_STREAMS];  // so HAL_ADC_ErrorCallback() can find the stream of an ADC

static void registerStream(AdcStream_t *stream)
{
    taskENTER_CRITICAL();
    for (int i = 0; i < MAX_ADC_STREAMS; i++) {
        if ((streams[i] == stream) || (streams[i] == NULL)) {    // already registered, or a free slot
            streams[i] = stream;
            break;
        }
    }
    taskEXIT_CRITICAL();
}

// ADC overrun or DMA error, called from the interrupt. adcStreamService() does the restart
void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *hadc)
{
    for (int i = 0; i < MAX_ADC_STREAMS; i++) {
        AdcStream_t *stream = streams[i];
        if ((stream != NULL) && (stream->hadc == hadc)) {    // this is the ADC that failed
            stream->error = true;
        }
    }
}

static void stopStream(AdcStream_t *stream)
{
    DMA_HandleTypeDef *dma = stream->hadc->DMA_Handle;

    __HAL_UNLOCK(stream->hadc);     // in case a HAL call failed half way and left it locked
    HAL_ADC_Stop_DMA(stream->hadc);
    if (dma->State != HAL_DMA_STATE_READY) {    // didn't stop cleanly, set the DMA up again
        HAL_DMA_Init(dma);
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

    // Turn off the half / full buffer interrupts before the first one can fire, they'd come thousands of times a second
    taskENTER_CRITICAL();
    HAL_ADC_Start_DMA(hadc, (uint32_t *)stream->buffer, stream->length);
    dma->Instance->CR &= ~(DMA_IT_TC | DMA_IT_HT | DMA_IT_DME);     // the transfer error interrupt stays on
    dma->Instance->FCR &= ~DMA_IT_FE;
    taskEXIT_CRITICAL();

    // HAL_ADC_Start_DMA() returns HAL_OK even if the DMA didn't start, so check the hardware
    bool dmaRunning = (dma->State == HAL_DMA_STATE_BUSY) && (dma->Instance->CR & DMA_SxCR_EN);
    bool adcOn = hadc->Instance->CR2 & ADC_CR2_ADON;

    stream->running = dmaRunning && adcOn;
    stream->startTick = xTaskGetTickCount();
    stream->lastPosition = __HAL_DMA_GET_COUNTER(dma);
    stream->stallCount = 0;
    return stream->running;
}

static bool hasStopped(AdcStream_t *stream)
{
    if (!stream->running || stream->error) {    // never started, or the interrupt reported an error
        return true;
    }

    uint32_t position = __HAL_DMA_GET_COUNTER(stream->hadc->DMA_Handle);
    if (position != stream->lastPosition) {    // the DMA is moving
        stream->stallCount = 0;
    } else if (stream->stallCount < stream->stallLimit) {    // can be the same spot by chance, so count a few
        stream->stallCount++;
    }
    stream->lastPosition = position;

    return stream->stallCount >= stream->stallLimit;
}

bool adcStreamStart(AdcStream_t *stream)
{
    registerStream(stream);
    stream->restarts = 0;
    bool started = startStream(stream);
    stream->lastRestartTick = stream->startTick;
    return started;
}

bool adcStreamService(AdcStream_t *stream, bool *restarted)
{
    TickType_t now = xTaskGetTickCount();
    bool restartNow = false;

    if (hasStopped(stream)) {
        stream->settled = false;
        restartNow = (now - stream->lastRestartTick) >= pdMS_TO_TICKS(ADC_STREAM_RESTART_GAP_MS);    // don't restart too often
        if (restartNow) {
            stream->lastRestartTick = now;
            stopStream(stream);
            startStream(stream);
            stream->restarts++;
        }
    } else if ((now - stream->startTick) >= pdMS_TO_TICKS(stream->settleMs)) {    // the whole buffer is new since the start
        stream->settled = true;
    }

    if (restarted != NULL) {
        *restarted = restartNow;
    }
    return stream->settled;
}
