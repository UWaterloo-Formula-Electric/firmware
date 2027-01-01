#include <string.h>

#include "FreeRTOS.h"
#include "bsp.h"
#include "debug.h"
#include "drive_by_wire.h"
#include "motorController.h"
#include "state_machine.h"
#include "stm32f7xx_hal.h"
#include "task.h"

// Useful links https://www.ganssle.com/debouncing-pt2.htm https://github.com/tcleg/Button_Debouncer/blob/master/C/button_debounce.c
#define DEBOUNCE_TIME_MS 50
#define BUTTON_TASK_PERIOD_MS 5
#define NUM_DEBOUNCE_CHECKS (DEBOUNCE_TIME_MS / BUTTON_TASK_PERIOD_MS)  // Holds the states that the particular port is transitioning through

static const struct {
    GPIO_TypeDef *port;
    uint16_t pin;
    VCU_Events_t event;
    const char *name;
} buttons[] = {
    { HV_TOGGLE_BUTTON_PORT, HV_TOGGLE_BUTTON_PIN, EV_BTN_HV_Toggle, "HV" },
    { EM_TOGGLE_BUTTON_PORT, EM_TOGGLE_BUTTON_PIN, EV_BTN_EM_Toggle, "EM" },
    { TC_TOGGLE_BUTTON_PORT, TC_TOGGLE_BUTTON_PIN, EV_BTN_TC_Toggle, "TC" },
    { ENDURANCE_TOGGLE_BUTTON_PORT, ENDURANCE_TOGGLE_BUTTON_PIN, EV_BTN_Endurance_Mode_Toggle, "endurance" },
    { REGEN_TOGGLE_BUTTON_PORT, REGEN_TOGGLE_BUTTON_PIN, EV_BTN_Regen_Toggle, "regen" },
    { COOLING_TOGGLE_BUTTON_PORT, COOLING_TOGGLE_BUTTON_PIN, EV_BTN_Cooling_Toggle, "cooling" },
};
#define NUM_BUTTONS (sizeof(buttons) / sizeof(buttons[0]))

static uint8_t readButtons(void)
{
    uint8_t pressed = 0;
    for (size_t i = 0; i < NUM_BUTTONS; i++) {
        if (HAL_GPIO_ReadPin(buttons[i].port, buttons[i].pin) == GPIO_PIN_RESET) {
            pressed |= 1u << i;
        }
    }
    return pressed;
}

void buttonTask(void *pvParameters) {
    uint8_t index = 0;
    uint8_t state[NUM_DEBOUNCE_CHECKS];

    memset(state, 0xFF, sizeof(state));
    uint8_t debouncedState = 0xFF;

    while (1) {
        const uint8_t lastDebouncedState = debouncedState;
        state[index] = readButtons();
        index = (index + 1) % NUM_DEBOUNCE_CHECKS;

        // Debounce the buttons
        debouncedState = 0xFF;  // Start with all bits set
        for (int i = 0; i < NUM_DEBOUNCE_CHECKS; i++) {
            debouncedState &= state[i];
        }

        const uint8_t newlyPressed = debouncedState & ~lastDebouncedState;
        for (size_t i = 0; i < NUM_BUTTONS; i++) {
            if (newlyPressed & (1u << i)) {
                if (buttons[i].event == EV_BTN_HV_Toggle) {
                    blockTorque();
                }
                DEBUG_PRINT("received %s button\n", buttons[i].name);
                fsmSendEvent(&VCUFsmHandle, buttons[i].event, portMAX_DELAY);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(BUTTON_TASK_PERIOD_MS));
    }
}