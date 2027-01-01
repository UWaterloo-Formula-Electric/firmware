#ifndef SIM_CAR_H
#define SIM_CAR_H
#include <stdbool.h>
#include <stdint.h>
#include "stm32f7xx_hal.h"
#include "main.h"

/* ------------------------------------------------- MCU side (simHal.c) ------------------------------------------------- */
bool hw_output(GPIO_TypeDef *port, uint16_t pin); // What the firmware drives the pin to
void hw_set_input(GPIO_TypeDef *port, uint16_t pin, bool high);
#define OUT(name)          hw_output(name##_GPIO_Port, name##_Pin)
#define IN_SET(name, high) hw_set_input(name##_GPIO_Port, name##_Pin, (high))
void hw_can_rx(CAN_HandleTypeDef *hcan, bool ext, uint32_t id, uint8_t len, const void *data); // From the tick only
void hw_uart_rx(char c);                                                                       // From the tick only
void hw_adc_set(ADC_HandleTypeDef *hadc, int index, uint32_t counts);
void hw_adc1_scan(const float *volts); // One scan of the coil currents and the 12 V
void hw_run_interrupts(void);
void hw_1ms(void);
extern bool hw_can_dead;        // Nobody acknowledges our frames on the car bus
extern uint32_t hw_reset_flags; // RCC->CSR at boot
extern bool hw_verbose;
extern bool hw_echo_uart;
extern int hw_preempt_one_in; // 0 is off
extern uint64_t hw_last_iwdg_us;
extern uint32_t hw_iwdg_max_gap_us;
extern int hw_software_resets;

/* ------------------------------------------------ Battery boards (simAms.c) ------------------------------------------------ */
#define AMS_DEVICES 10
#define AMS_CELLS   140
extern float ams_cell_v[AMS_CELLS];
extern float ams_temp_c[AMS_CELLS];
extern bool ams_powered;                      // False: no chip answers
extern bool ams_link_broken[AMS_DEVICES + 1]; // 0 is BMU CS1 to device 0, 10 the return link to CS2
extern int ams_noise_one_in;                  // One in this many answers has a flipped bit, 0 is never
extern int ams_link_lossy[AMS_DEVICES + 1];   // Of 100000 transfers, how many a link loses, and how many it cuts short
extern bool ams_dead[AMS_DEVICES];            // This chip answers nobody and passes nothing on
void ams_init(void);
void ams_cs(int side, bool low);
void ams_transfer_start(int side);
void ams_transfer(int side, const uint8_t *tx, uint8_t *rx, int len);
void ams_1ms(void);
int ams_cells_balancing(void);
void ams_reset_chip(int dev, bool thermal);
void ams_preset_split(int link);
int ams_comm_bk_set(void);
int ams_wrong_config(void);
// Traffic sent into a port that is set up for the other direction, both chip selects low at once, transfers per end
extern uint32_t ams_direction_conflicts, ams_both_cs_low, ams_side_transfers[2];
extern uint32_t ams_bad_command_pec, ams_bad_data_pec, ams_commands, ams_lost_commands, ams_unknown_commands;

/* ------------------------------------------------- The car (simCar.c) ------------------------------------------------- */
typedef struct {
    // Set by the scripts
    float lv_volts;
    bool bots, acc, bspd, hvd, tsms; // True: closed
    bool brb_pressed;
    bool ams_reset, imd_reset; // Buttons held down
    bool imd_ok;               // The IMD's OK output
    uint16_t imd_faults;
    bool imd_can;
    int latch_drops_with_loop; // The latch relays lose their supply when the loop before them opens
    int contact_open_ms;       // How long the main contactors take to open without coil power
    int inrush_dip_ms;         // After a coil switches on every sense pin reads low for this long, the coils stay powered
    bool ivt_on;
    bool ivt_i_stuck; // Keeps sending the same current
    int ivt_i_period_ms, ivt_u_period_ms;
    float inverter_amps;  // What the inverters draw when HV is up
    bool inverter_obeys;  // Stops when the BMU warns about opening the contactors
    int inverter_stop_ms; // and takes this long
    float bus_farads;
    bool pcu_stage2;
    bool pos_stuck_open, neg_stuck_open, pre_stuck_open, discharge_open;
    bool lev200;           // The main contactors are LEV200s, else AEV250s
    float pulse_khz;       // How fast the economizer of an AEV250 switches
    float pull_in_ms;      // Before that starts
    bool pos_economizer_dead;
    float sense_offset[2]; // Of the coil current sense in A, neg and pos
    bool pos_coil_dead;    // Draws no current
    bool pos_driver_shorted;
    bool vcu_alive, pdu_alive;
    // The state of the car
    bool ams_latch, imd_latch;
    bool il_power;
    bool pos_closed, neg_closed, pre_closed; // Contacts
    float bus_volts, pack_amps;
    float pack_volts;
} Car;
extern Car car;
void plant_init(void);
void plant_1ms(void);

/* What the BMU sent on the car bus */
typedef struct {
    int hv_on, hv_off; // BMU_HV_Power_State messages
    int last_hv;       // -1: none yet
    int dtc_count[256];
    uint32_t dtc_last_data[256];
    int dtc_last_severity[256];
    uint32_t frames;
    int charger_frames;
    uint8_t charger_last_stop;
} CanLog;
extern CanLog canlog;
void plant_can_tx(CAN_HandleTypeDef *hcan, uint32_t id, uint8_t len, const uint8_t *data);

/* Things that must never happen, checked every ms */
typedef struct {
    int closes_after_fatal;
    int closes_after_latch;  // HV came back after the IMD or AMS latch opened, without a BMU reset
    int closes_onto_voltage; // Contacts closed with more than 60 V across them
    float worst_close_volts;
    int opens_under_load; // Contacts opened with more than 5 A
    float worst_open_amps;
    int dcdc_without_hv;              // DC-DC on while a main contactor isn't told to close
    int cmd_closed_in_hv_disable;     // ms in HV_Disable with a contactor told to close
    int balancing_loop_open_ms;       // ms of balancing with the shutdown loop open, longest in a row
    uint32_t max_open_after_fatal_ms; // Longest that a contactor stayed told to close once the state was fatal
} Checks;
extern Checks checks;
uint32_t fsm_state(void);
const char *fsm_state_name(uint32_t s);

/* ------------------------------------------------- Scripts (bmuSimTest.c) ------------------------------------------------- */
void script_start(const char *name, uint32_t seed);
void script_1ms(void);
uint32_t sim_rand(void);
void sim_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void script_done(void);
#endif
