#ifndef SIGNAL_MEASUREMENT_H
#define SIGNAL_MEASUREMENT_H

#include <stdbool.h>
#include <stdint.h>

/*
 * ============================================================================
 * SINGLE-CHANNEL version (ADC0 only).
 * ============================================================================
 *
 * Drop-in replacement for the dual-ADC interleaved version.  The public API and
 * the SignalMeasurement struct are identical, so main.c and tjc_display.c
 * compile unchanged.  Only this folder needs to be swapped in the project.
 *
 * Why single channel gives better numbers:
 *   The two ADCs sample two different pins (PA27 / PB21) that are only tied
 *   together on the board.  Their offset, gain and aperture-time mismatch land
 *   straight on Vpp and RMS, and each ADC's sampling switch kicks charge into
 *   the shared node while the other one is still settling.  ADC0 on its own is
 *   a clean, uniformly sampled record with none of that.
 *
 * Hardware assumptions - these match the current SysConfig, nothing to change:
 *   ADC0        : PA27 = ADC0 channel 0, VDDA/VSSA reference, 12 bit
 *   sample time : 75 ns (3 ULPCLK clocks at 40 MHz)
 *   trigger     : TIMG0 CC0 compare event, repeat mode, TRIGGER_NEXT
 *   timer       : 12 ticks at 40 MHz = 300 ns period  ->  3.333 MSPS
 *   DMA         : CH0, 32-bit words, FIFO packs two 12-bit results per word
 *   ADC1        : left idle.  It is still initialised by SysConfig but this
 *                 file never enables its DMA or reads its results.
 *
 * At 3.333 MSPS with SIGNAL_SAMPLE_COUNT = 8192 samples:
 *   record length     = 8192 / 3.333 MHz = 2.458 ms
 *   FFT bin spacing   = 3.333 MHz / 8192 = 406.9 Hz  (inside the 500 Hz spec)
 *   points per cycle  = 333 at 10 kHz, 16.7 at the 200 kHz band edge
 *
 * If the TIMG0 period in SysConfig changes, only SIGNAL_SAMPLE_RATE_HZ below
 * needs updating - signal_measurement.c fails the build if the two disagree.
 */

/*
 * IMPORTANT - sample rate calibration.
 *
 * Every frequency reading scales directly with this number.
 *   1. Feed a known, accurate sine (for example exactly 100.000 kHz).
 *   2. Read the frequency shown on the HMI.
 *   3. new_rate = old_rate * f_true / f_shown
 */
/* Must match the TIMG0 period: 40 MHz / (LOAD_VALUE + 1).
 * 12 ticks -> 3.333 MSPS.  signal_measurement.c checks this at compile time. */
#define SIGNAL_SAMPLE_RATE_HZ       (3333333UL)
#define SIGNAL_SAMPLE_COUNT         (8192U)
#define SIGNAL_WAVE_POINT_COUNT     (400U)
#define SIGNAL_SPECTRUM_POINT_COUNT (400U)

/* Analysis band.  Question 1 is 10 kHz..200 kHz; raise the upper limit to
 * 500000 for question 2. */
#define SIGNAL_BAND_MIN_HZ (10000UL)
#define SIGNAL_BAND_MAX_HZ (200000UL)

/*
 * Calibration constants for the voltage present at PA27.
 *
 * SIGNAL_ADC_REFERENCE_MV : measure the actual VDDA with a good meter.  The
 *                           nominal 3300 can easily be off by 0.5 %, which is
 *                           1.2 mV on a 250 mV reading.
 * SIGNAL_FRONTEND_GAIN    : measured AC gain from the BNC input to PA27.
 *                           THIS MUST MATCH THE REAL FRONT END.  Leaving it at
 *                           1.0 while the board actually has a gain of 8 makes
 *                           every voltage read 8 times too small.
 */
#define SIGNAL_ADC_REFERENCE_MV (3300.0f)
#define SIGNAL_FRONTEND_GAIN    (1.0f)

/*
 * Final bench calibration, applied after the reference/front-end scaling:
 *
 *   corrected_mV = measured_mV * SCALE + OFFSET_MV
 *
 * Vpp, true RMS and spectral amplitudes do not have to share one correction
 * factor, so each gets its own pair.
 */
#define SIGNAL_VPP_CAL_SCALE           (1.0f)
#define SIGNAL_VPP_CAL_OFFSET_MV       (0.0f)
#define SIGNAL_RMS_CAL_SCALE           (1.0f)
#define SIGNAL_RMS_CAL_OFFSET_MV       (0.0f)
#define SIGNAL_COMPONENT_CAL_SCALE     (1.0f)
#define SIGNAL_COMPONENT_CAL_OFFSET_MV (0.0f)

/*
 * Waveform/spectrum vertical scaling.
 *
 * A TJC waveform component only accepts values from 0 to (component height-1);
 * anything larger is clipped, which shows up as a trace with its peaks cut off.
 * SIGNAL_WAVE_HEIGHT must match the height in pixels of the waveform component
 * in the HMI project.
 */
#define SIGNAL_WAVE_HEIGHT    (200U)
#define SIGNAL_WAVE_MAX_VALUE (SIGNAL_WAVE_HEIGHT - 1U)
#define SIGNAL_WAVE_CENTER    (SIGNAL_WAVE_HEIGHT / 2U)
/* Leave headroom so a slightly high peak is still visible. */
#define SIGNAL_WAVE_AMPLITUDE ((SIGNAL_WAVE_HEIGHT * 45U) / 100U)

/* Number of consecutive frames combined by the median filter. */
#define SIGNAL_HISTORY_DEPTH (3U)

/* Highest harmonic order searched.  The task statement's own example uses the
 * 3rd and 4th harmonics, so this must be well above 3. */
#define SIGNAL_MAX_HARMONIC_ORDER (8U)

typedef struct {
    uint32_t vpp_mv_x10;
    uint32_t rms_mv_x10;
    uint32_t fundamental_hz;
    uint32_t harmonic_mv_x10[3];
    uint32_t harmonic_hz[3];
    uint8_t  harmonic_order[3];
    bool     harmonic_present[3];
    uint8_t  cycle_count;
    uint8_t  waveform[SIGNAL_WAVE_POINT_COUNT];
    uint8_t  spectrum[SIGNAL_SPECTRUM_POINT_COUNT];
} SignalMeasurement;

bool SignalMeasurement_init(void);
bool SignalMeasurement_capture(void);
bool SignalMeasurement_analyze(SignalMeasurement *result);
void SignalMeasurement_setCycleCount(uint8_t cycles);
void SignalMeasurement_resetHistory(void);

/* Remaining DMA samples after the last capture.  0 means the block completed.
 * The second argument exists only for API compatibility with the dual-ADC
 * version and is always reported as 0. */
void SignalMeasurement_getDmaRemaining(uint16_t *adc0, uint16_t *adc1);

/* Mean code of the raw ADC record.  With a correct mid-scale bias this should
 * sit near 2048; near 0 or 4095 means the analog input path is at fault.  Both
 * outputs return the same ADC0 value here. */
void SignalMeasurement_getRawMeans(uint16_t *adc0, uint16_t *adc1);

const uint16_t *SignalMeasurement_samples(void);
const uint16_t *SignalMeasurement_samples1(void);

#endif
