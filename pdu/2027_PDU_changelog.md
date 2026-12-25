In the new 2027_PDU, the main things we are changing from the previous year's firmware has to do with the huge board revision.

The new 2027_PDU accomodates much more load channels, 3 types of load switches, a new mux, a new temp sensor, new thermistors, new power path controllers, and a new LIPO charger. All of these were brought up in the firmware (aside from the LIPO charger currently, which isn't set to be used in 2027).

Aside from just writing new drivers, there are some fundamental differences in our PDU.

1. Previously, load channels were freely turned on and off in different places in the code. For this year's firmware, we want to properly control and sort of automate the load channel controls to be able to 
regulate how they are enabled and disabled. loadChannels.c, loadProtection.c, and loadSensor.c are responsible for these controls. loadSensor periodically checks the current and the fault signal of every load channel, loadProtection takes measurements over time to decide whether or not we want to cut individual load channels, and loadChannels would perform these operations.

2. For the power path controllers now on the 2027 PDU, we want to be able to supervisor the LV power source and determine which source is currently used as LV and its voltage/current level at any given time to report faults or block the LiPo from being used. In addition, powerSupervisor allows us to shed a preset configuration of loadChannels based on observed total LV voltage, current draw, power path FET temps, etc.

3. Some improvements were made with how we currently sample voltage and temp, including oversampling ADCs and averaging out, and aappling first-order filtering through software, which allows measurements to be more noise-resilient. The ADC can also restart itself a nd correct readings if it's reference drifts.

4. On the PDU state machine, we want to immediately turn on load channels isntead of waiting for EV_INIT, because there could be scenarios where fatal errors occur BEFORE EV_Init, and so the baord would just not enable load channels at all. This is a very small situation of happening though, so I'm not sure it matters much and might be undone. Some other changes were made to handle inverter faults that previously could result in frozen states or ignored future faults.

5. On a PDU crash, the PDU now has the ability to restart and report its exact type of fault,  when previously it wouldn't do this. After a PDU crash, loads stay off for at least 1 s, so the VCU and BMU should reboot and the contactors open. Getting back to driving means turning HV on again with a full precharge, then EM with the brake pressed and no throttle, and the latch buttons outside of the car pressed. After 3 crashes in a row, loads stay off until GLVMS is cycled. In case of a cryystal failure, the PDU switched tothe MCUs internal oscillator rather than crashing, and sends a warning DTC.

6. There is now a lot more reporting across DTCs and more helpful information on CAN messages. DTCs were made to be much more descriptive of what is actually happening.

7. PDU_ChannelStatus is now sent every time a load turns on or off, also while driving. This needs the VCU firmware from 2027_VCU since older VCU firmware takes any PDU_ChannelStatus it gets while driving as "motor controllers off".