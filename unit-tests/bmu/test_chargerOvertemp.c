#include "unity.h"

#include "chargerOvertemp.h"

#define TEMP_OK_C       30.0f
#define TEMP_HOT_C      50.0f
#define MS_OK           100

ChargeOtState_t state;

void setUp() {
    chargeOt_reset(&state);
}

void tearDown() {}

// Run the same readings n times, return the last decision
static ChargeDecision_t decideTimes(int n, bool chargerHot, uint32_t ms, bool everReceived, float tempC)
{
    ChargeDecision_t d = CHARGE_CONTINUE;
    for (int i = 0; i < n; i++) {
        d = chargeOt_decide(&state, chargerHot, ms, everReceived, tempC);
    }
    return d;
}

void test_all_fine_continues()
{
    TEST_ASSERT_EQUAL(CHARGE_CONTINUE, decideTimes(10, false, MS_OK, true, TEMP_OK_C));
}

void test_charger_hot_stops()
{
    TEST_ASSERT_EQUAL(CHARGE_STOP_CHARGER_OT, decideTimes(3, true, MS_OK, true, TEMP_OK_C));
}

void test_battery_hot_stops()
{
    TEST_ASSERT_EQUAL(CHARGE_STOP_BATTERY_OT, decideTimes(3, false, MS_OK, true, TEMP_HOT_C));
}

void test_both_hot_reports_charger_first()
{
    TEST_ASSERT_EQUAL(CHARGE_STOP_CHARGER_OT, decideTimes(3, true, MS_OK, true, TEMP_HOT_C));
}

void test_exactly_45C_continues()
{
    TEST_ASSERT_EQUAL(CHARGE_CONTINUE, decideTimes(10, false, MS_OK, true, 45.0f));
}

void test_just_above_45C_stops()
{
    TEST_ASSERT_EQUAL(CHARGE_STOP_BATTERY_OT, decideTimes(3, false, MS_OK, true, 45.1f));
}

void test_debounce_two_bad_readings_continue()
{
    TEST_ASSERT_EQUAL(CHARGE_CONTINUE, decideTimes(2, true, MS_OK, true, TEMP_HOT_C));
}

void test_debounce_good_reading_resets_count()
{
    decideTimes(2, true, MS_OK, true, TEMP_HOT_C);
    decideTimes(1, false, MS_OK, true, TEMP_OK_C);
    TEST_ASSERT_EQUAL(CHARGE_CONTINUE, decideTimes(2, true, MS_OK, true, TEMP_HOT_C));
    TEST_ASSERT_EQUAL(CHARGE_STOP_CHARGER_OT, decideTimes(1, true, MS_OK, true, TEMP_HOT_C));
}

void test_latch_no_auto_resume_after_cooling()
{
    decideTimes(3, false, MS_OK, true, TEMP_HOT_C);
    TEST_ASSERT_EQUAL(CHARGE_STOP_BATTERY_OT, decideTimes(10, false, MS_OK, true, TEMP_OK_C));
}

void test_reset_clears_latch()
{
    decideTimes(3, true, MS_OK, true, TEMP_OK_C);
    chargeOt_reset(&state);
    TEST_ASSERT_EQUAL(CHARGE_CONTINUE, decideTimes(1, false, MS_OK, true, TEMP_OK_C));
}

void test_timeout_at_3000ms_continues()
{
    TEST_ASSERT_EQUAL(CHARGE_CONTINUE, decideTimes(1, false, 3000, true, TEMP_OK_C));
}

void test_timeout_after_3000ms_stops()
{
    TEST_ASSERT_EQUAL(CHARGE_STOP_COMMS_LOST, decideTimes(1, false, 3001, true, TEMP_OK_C));
}

void test_never_received_stops()
{
    TEST_ASSERT_EQUAL(CHARGE_STOP_COMMS_LOST, decideTimes(1, false, 0, false, TEMP_OK_C));
}

void test_comms_lost_latches()
{
    decideTimes(1, false, 5000, true, TEMP_OK_C);
    TEST_ASSERT_EQUAL(CHARGE_STOP_COMMS_LOST, decideTimes(5, false, MS_OK, true, TEMP_OK_C));
}
