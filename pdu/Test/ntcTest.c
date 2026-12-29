/*
 * PC test of the thermistor conversion (pdu/Src/ntc.c): the R/T table of the pack thermistor, the B equation of the
 * board thermistors, the open and short limits and the plausibility rule for cold readings. Not part of the
 * firmware build.
 *
 * Build and run from the repo root:
 *     gcc -std=c11 -Wall -Wextra -Werror -Ipdu/Inc pdu/Test/ntcTest.c pdu/Src/ntc.c -lm -o /tmp/ntcTest && /tmp/ntcTest
 *
 * The table in ntc.c was typed in from TDK's data sheet. A typing mistake there would shift the pack temperature
 * limits without anything else noticing, so every entry is checked here against two other columns of the same data
 * sheet: the temperature coefficient printed next to each resistance, and the part's B25/100 value.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "ntc.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
        checks++; \
        if (!(cond)) { \
            failures++; \
            printf("  FAIL line %d: %s\n", __LINE__, #cond); \
        } \
    } while (0)

// Temperature coefficient column of TDK's R/T table for characteristic 8016, in % per K, -55 C to 155 C in 5 C steps
static const float TDK_8016_ALPHA[] = {
    7.4f, 7.2f, 6.9f, 6.7f, 6.4f, 6.2f, 6.0f, 5.8f, 5.6f, 5.5f, 5.3f, 5.1f, 5.0f, 4.8f, 4.7f, 4.5f, 4.4f, 4.3f, 4.1f,
    4.0f, 3.9f, 3.8f, 3.7f, 3.6f, 3.5f, 3.4f, 3.3f, 3.2f, 3.2f, 3.1f, 3.0f, 2.9f, 2.9f, 2.8f, 2.7f, 2.6f, 2.6f, 2.5f,
    2.5f, 2.4f, 2.4f, 2.3f, 2.3f
};

// Pack thermistor as tempSensor.c configures it: 10 k pull-up, 10 k at 25 C, TDK curve 8016
static const NtcCfg_t PACK = {10000.0f, 10000.0f, 3988.0f, &NTC_RT_TDK_8016};
// Board thermistors: 10 k pull-up, Murata NCU18XH103F60RB, B equation
static const NtcCfg_t BOARD = {10000.0f, 10000.0f, 3434.0f, NULL};

// ADC counts the divider gives for a thermistor resistance
static uint16_t countsFor(float ohms)
{
    return (uint16_t)lroundf(NTC_ADC_FULL_SCALE * ohms / (ohms + 10000.0f));
}

static float packTempFor(float ohms)
{
    float tempC = -999.0f;
    if (ntcCountsToTemp(&PACK, countsFor(ohms), &tempC) != NTC_OK)
    {
        return -999.0f;
    }
    return tempC;
}

int main(void)
{
    const NtcRtTable_t *t = &NTC_RT_TDK_8016;
    const int n = (int)t->count;

    printf("1. Shape of the table\n");
    CHECK(n == 43);
    CHECK(n == (int)(sizeof(TDK_8016_ALPHA) / sizeof(TDK_8016_ALPHA[0])));
    CHECK(t->firstTempC == -55.0f && t->stepC == 5.0f);
    CHECK(t->ratio[16] == 1.0f);                            // 25 C
    for (int i = 1; i < n; i++)
    {
        CHECK(t->ratio[i] < t->ratio[i - 1]);
    }

    printf("2. B25/100 of the table against the data sheet value (3988 K +/- 1 %%)\n");
    {
        float b = logf(t->ratio[16] / t->ratio[31]) / ((1.0f / 298.15f) - (1.0f / 373.15f));
        printf("   B25/100 from the table: %.0f K\n", (double)b);
        CHECK(fabsf(b - 3988.0f) < 5.0f);
    }

    printf("3. Slope at every entry against the data sheet's temperature coefficient column\n");
    for (int i = 1; i < (n - 1); i++)
    {
        // Central difference over the two neighbours, in % per K
        float alpha = 100.0f * logf(t->ratio[i - 1] / t->ratio[i + 1]) / (2.0f * t->stepC);
        if (fabsf(alpha - TDK_8016_ALPHA[i]) >= 0.1f)
        {
            printf("   entry %d (%.0f C): table slope %.2f, data sheet %.1f\n", i,
                   (double)(t->firstTempC + ((float)i * t->stepC)), (double)alpha, (double)TDK_8016_ALPHA[i]);
        }
        CHECK(fabsf(alpha - TDK_8016_ALPHA[i]) < 0.1f);
    }

    printf("4. Conversion through the 10 k divider at every table point from -40 C to 125 C\n");
    for (int i = 3; i <= 36; i++)
    {
        float wantC = t->firstTempC + ((float)i * t->stepC);
        float gotC = packTempFor(10000.0f * t->ratio[i]);
        // One ADC count is 0.02 C at 25 C and 0.3 C at 125 C
        float tol = (wantC > 100.0f) ? 0.35f : 0.2f;
        if (fabsf(gotC - wantC) >= tol)
        {
            printf("   %.0f C reads %.2f C\n", (double)wantC, (double)gotC);
        }
        CHECK(fabsf(gotC - wantC) < tol);
    }

    printf("5. Between table points, and the limits the power supervisor uses\n");
    {
        // Half way between two entries in ln(R) is half way in temperature, to well within 0.1 C
        float mid = packTempFor(10000.0f * sqrtf(t->ratio[23] * t->ratio[24]));     // between 60 C and 65 C
        CHECK(fabsf(mid - 62.5f) < 0.15f);
        mid = packTempFor(10000.0f * sqrtf(t->ratio[6] * t->ratio[7]));             // between -25 C and -20 C
        CHECK(fabsf(mid - (-22.5f)) < 0.15f);

        printf("   60 C is %u counts, -20 C is %u counts, open is above %u, short is below %u\n",
               (unsigned)countsFor(2488.0f), (unsigned)countsFor(97070.0f), (unsigned)NTC_OPEN_COUNTS,
               (unsigned)NTC_SHORT_COUNTS);
        CHECK(countsFor(97070.0f) < (NTC_OPEN_COUNTS - 200U));      // -20 C is nowhere near "open"
        CHECK(countsFor(2488.0f) > (NTC_SHORT_COUNTS + 200U));      // 60 C is nowhere near "short"

        // What the old placeholder (B equation with 3435 K) would have made of this thermistor at 60 C
        const NtcCfg_t placeholder = {10000.0f, 10000.0f, 3435.0f, NULL};
        float oldC = 0.0f;
        CHECK(ntcCountsToTemp(&placeholder, countsFor(2488.0f), &oldC) == NTC_OK);
        printf("   the 3435 K placeholder would have read 60 C as %.1f C\n", (double)oldC);
        CHECK(oldC > 64.0f);
    }

    printf("6. Ends of the table, open and short\n");
    {
        float tempC = 0.0f;
        float ohms = 0.0f;
        CHECK(packTempFor(1.2e6f) == -55.0f);                       // colder than the table: held at its end
        CHECK(fabsf(packTempFor(150.0f) - 155.0f) < 0.001f);        // hotter than the table: held at its end
        CHECK(ntcCountsToTemp(&PACK, 4095U, &tempC) == NTC_OPEN);
        CHECK(ntcCountsToTemp(&PACK, (uint16_t)(NTC_OPEN_COUNTS + 1U), &tempC) == NTC_OPEN);
        CHECK(ntcCountsToTemp(&PACK, (uint16_t)NTC_OPEN_COUNTS, &tempC) == NTC_OK);
        CHECK(ntcCountsToTemp(&PACK, 0U, &tempC) == NTC_SHORT);
        CHECK(ntcCountsToTemp(&PACK, (uint16_t)(NTC_SHORT_COUNTS - 1U), &tempC) == NTC_SHORT);
        CHECK(ntcCountsToTemp(&PACK, (uint16_t)NTC_SHORT_COUNTS, &tempC) == NTC_OK);
        CHECK(ntcCountsToOhms(&PACK, 2048U, &ohms) == NTC_OK && fabsf(ohms - 10000.0f) < 1.0f);
    }

    printf("7. Board thermistors still use the B equation\n");
    {
        float tempC = 0.0f;
        CHECK(ntcCountsToTemp(&BOARD, 2048U, &tempC) == NTC_OK && fabsf(tempC - 25.0f) < 0.05f);
        // B equation by hand: 10 k * exp(3434 * (1/358.15 - 1/298.15)) = 1452 Ohm at 85 C
        CHECK(ntcCountsToTemp(&BOARD, countsFor(1452.0f), &tempC) == NTC_OK && fabsf(tempC - 85.0f) < 0.3f);
    }

    printf("8. A cold pack reading is only believed if the board is not far warmer\n");
    {
        // (reading, check below, have a reference, coldest board sensor, most it may be below the board)
        CHECK(ntcColdReadingPlausible(25.0f, 0.0f, true, 60.0f, 50.0f));        // not below freezing: never questioned
        CHECK(ntcColdReadingPlausible(0.0f, 0.0f, false, 0.0f, 50.0f));
        CHECK(ntcColdReadingPlausible(-25.0f, 0.0f, true, -5.0f, 50.0f));       // cold day, cold board: real
        CHECK(ntcColdReadingPlausible(-5.0f, 0.0f, true, 40.0f, 50.0f));        // 45 C under the board: still real
        CHECK(!ntcColdReadingPlausible(-55.0f, 0.0f, true, 30.0f, 50.0f));      // unplugged, room temperature board
        CHECK(!ntcColdReadingPlausible(-41.0f, 0.0f, true, 85.0f, 50.0f));      // unplugged, hot board, leaking clamp
        CHECK(!ntcColdReadingPlausible(-20.0f, 0.0f, true, 105.0f, 50.0f));
        CHECK(!ntcColdReadingPlausible(-10.0f, 0.0f, false, 0.0f, 50.0f));      // nothing to compare with
        CHECK(ntcColdReadingPlausible(-20.0f, 0.0f, true, 30.0f, 50.0f));       // exactly at the allowed gap
        CHECK(!ntcColdReadingPlausible(-20.1f, 0.0f, true, 30.0f, 50.0f));
    }

    printf("\n%d checks, %d failed\n", checks, failures);
    return (failures == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
