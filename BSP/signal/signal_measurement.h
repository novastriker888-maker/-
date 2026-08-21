#ifndef SIGNAL_MEASUREMENT_H
#define SIGNAL_MEASUREMENT_H

#include <stdbool.h>
#include <stdint.h>

/*
 * IMPORTANT - sample rate calibration.
 *
 * Accuracy profile: each ADC is externally triggered at 40 MHz / 12 =
 * 3.333 MSPS.  CC0 and CC1 are 150 ns apart, giving a uniform
 * 6.667 MSPS interleaved stream while retaining margin for 75 ns acquisition
 * plus the 12-bit conversion time.
 *
 * Calibration procedure:
 *   1. Feed a known, accurate sine (for example exactly 100.000 kHz).
 *   2. Read the frequency shown on the HMI.
 *   3. new_rate = old_rate * f_true / f_shown
 */
/* A full 4 MSPS per ADC would require a 250 ns period.  At a 40 MHz ADCCLK the
 * configured 75 ns acquisition plus 8-clock conversion is about 275 ns, so
 * forcing 4 MSPS would drop triggers or worsen high-frequency settling. */
#define SIGNAL_ADC_SAMPLE_RATE_HZ   (3333333UL)
#define SIGNAL_SAMPLE_RATE_HZ       SIGNAL_ADC_SAMPLE_RATE_HZ
#define SIGNAL_INTERLEAVED_RATE_HZ  (2UL * SIGNAL_ADC_SAMPLE_RATE_HZ)
#define SIGNAL_SAMPLE_COUNT         (8192U)
#define SIGNAL_INTERLEAVED_COUNT    (2U * SIGNAL_SAMPLE_COUNT)
#define SIGNAL_WAVE_POINT_COUNT     (400U)
#define SIGNAL_SPECTRUM_POINT_COUNT (400U)

/* Analysis band.  Question 1 is 10 kHz..200 kHz; raise the upper limit to
 * 500000 for question 2. */
#define SIGNAL_BAND_MIN_HZ (10000UL)
#define SIGNAL_BAND_MAX_HZ (200000UL)

/*
 * Calibration constants for the voltage present at the tied PA27/PB21 input.
 *
 * SIGNAL_ADC_REFERENCE_MV : measure the actual VDDA with a good meter and
 *                           enter it here.  The nominal 3300 can easily be off
 *                           by 0.5 %, which is 1.2 mV on a 250 mV reading.
 * SIGNAL_FRONTEND_GAIN    : measured AC gain from the BNC input to the tied
 *                           PA27/PB21 ADC input node.
 *                           Keep 1.0 only while the front end merely biases
 *                           and buffers the signal.
 */
#define SIGNAL_ADC_REFERENCE_MV (3300.0f)
#define SIGNAL_FRONTEND_GAIN    (1.0f)

/*
 * Final bench calibration, applied after ADC-reference/front-end scaling.
 * Keep the defaults while bringing the signal chain up.  After measuring the
 * same signal at the BNC input with an oscilloscope, fit each displayed
 * quantity independently:
 *
 *   corrected_mV = measured_mV * SCALE + OFFSET_MV
 *
 * Vpp, true RMS and spectral-amplitude errors do not have to be identical, so
 * sharing one correction factor would make the <=5 mV limits harder to meet.
 */
#define SIGNAL_VPP_CAL_SCALE           (1.0f)
#define SIGNAL_VPP_CAL_OFFSET_MV       (0.0f)
#define SIGNAL_RMS_CAL_SCALE           (1.0f)
#define SIGNAL_RMS_CAL_OFFSET_MV       (0.0f)
#define SIGNAL_COMPONENT_CAL_SCALE     (1.0f)
#define SIGNAL_COMPONENT_CAL_OFFSET_MV (0.0f)

/*
 * ADC1-to-ADC0 interleave trim.  Each frame removes the independent DC offset
 * and estimates only the stable AC gain mismatch.  Timing is fixed by TIMG0;
 * it is deliberately not inferred from a possibly multi-harmonic waveform.
 * These constants are optional final bench trims:
 *
 *   ADC1 corrected = mean0 + (ADC1-mean1) * auto_gain * GAIN_TRIM
 *                    + OFFSET_TRIM_COUNTS
 *
 * TIME_TRIM_FRACTION is measured in one ADC0 sample period.  Positive moves
 * ADC1 samples later.  Leave it at zero first; only trim it with a clean
 * high-frequency sine while minimizing the Fs/2 interleave spur.
 */
#define SIGNAL_ADC1_GAIN_TRIM          (1.0f)
#define SIGNAL_ADC1_OFFSET_TRIM_COUNTS (0.0f)
#define SIGNAL_ADC1_TIME_TRIM_FRACTION (0.0f)

/*
 * Waveform/spectrum vertical scaling.
 *
 * A TJC waveform component only accepts values from 0 to (component height-1);
 * anything larger is clipped, which shows up as a trace with its peaks cut
 * off.  SIGNAL_WAVE_HEIGHT must therefore match the height in pixels of the
 * waveform component in the HMI project.
 */
#define SIGNAL_WAVE_HEIGHT    (200U)
#define SIGNAL_WAVE_MAX_VALUE (SIGNAL_WAVE_HEIGHT - 1U)
#define SIGNAL_WAVE_CENTER    (SIGNAL_WAVE_HEIGHT / 2U)
/* Leave a little headroom so a slightly high peak is still visible. */
#define SIGNAL_WAVE_AMPLITUDE ((SIGNAL_WAVE_HEIGHT * 45U) / 100U)

/* Number of consecutive frames combined by the median filter. */
#define SIGNAL_HISTORY_DEPTH (3U)

/* At the 10 kHz minimum fundamental, a valid component at the 200 kHz upper
 * edge can be the 20th harmonic. */
#define SIGNAL_MAX_HARMONIC_ORDER (20U)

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
bool SignalMeasurement_rebuildWaveform(SignalMeasurement *result);
void SignalMeasurement_getDmaRemaining(uint16_t *adc0, uint16_t *adc1);
void SignalMeasurement_setCycleCount(uint8_t cycles);
void SignalMeasurement_resetHistory(void);
const uint16_t *SignalMeasurement_samples(void);
const uint16_t *SignalMeasurement_samples1(void);
/* Mean code of each raw ADC buffer.  With a correct 1.65 V bias both should sit
 * near 2048; a value near 0 or 4095 means the analog path is not working. */
void SignalMeasurement_getRawMeans(uint16_t *adc0, uint16_t *adc1);
void SignalMeasurement_getRawRanges(uint16_t *min0, uint16_t *max0,
    uint16_t *min1, uint16_t *max1);

#endif
