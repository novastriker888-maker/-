#include "signal_measurement.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "arm_math.h"
#include "ti_msp_dl_config.h"

#define FFT_SAMPLE_COUNT        (SIGNAL_SAMPLE_COUNT / 2U)
#define FFT_COMPLEX_COUNT       (FFT_SAMPLE_COUNT * 2U)
#define FFT_SAMPLE_RATE_HZ      (SIGNAL_SAMPLE_RATE_HZ / 2U)
#define FFT_INPUT_PEAK          (30000L)
/* A valid 8192-point frame takes about 2.46 ms at 3.333 MSPS.  Keep ample margin but
 * fail quickly enough that the HMI does not appear stuck on INIT OK. */
#define CAPTURE_TIMEOUT_LOOPS   (2000000UL)
#define COMPONENT_MIN_MV_X10    (15U)
#define PI_F                    (3.14159265358979323846f)
#define TWO_PI_F                (6.2831853071795864769f)
#define ADC_CODE_COUNT          (4096U)
#define ADC_FULL_SCALE_COUNTS   (4096.0f)
#define ADC_CLIP_MARGIN_COUNTS  (16U)
#define TIME_FREQ_MIN_INTERVALS (4U)
#define TIME_FREQ_MAX_SPREAD    (0.20f)

#define BIN_HZ ((float) FFT_SAMPLE_RATE_HZ / (float) FFT_SAMPLE_COUNT)
#define FFT_FIRST_BIN \
    ((SIGNAL_BAND_MIN_HZ * FFT_SAMPLE_COUNT + FFT_SAMPLE_RATE_HZ - 1U) / \
        FFT_SAMPLE_RATE_HZ)
#define FFT_LAST_BIN \
    ((SIGNAL_BAND_MAX_HZ * FFT_SAMPLE_COUNT) / FFT_SAMPLE_RATE_HZ)

/* The ADC0 quantiles below provide a robust scale for the fixed-point FFT. */
#define VPP_TAIL_SAMPLES (SIGNAL_SAMPLE_COUNT / 500U)

/* Gain matching is stable because it uses all 8192 samples.  Aperture phase is
 * fixed by TIMG0 and must not be estimated from the signal waveform. */
#define ADC1_MIN_GAIN              (0.90f)
#define ADC1_MAX_GAIN              (1.10f)
#define SIGNAL_TRIGGER_CC0_TICKS   (3U)
#define SIGNAL_TRIGGER_CC1_TICKS   (9U)

#if SIGNAL_TRIGGER_TIMER_INST_LOAD_VALUE != 11U
#error "Accuracy profile requires a 12-tick (300 ns) trigger timer period"
#endif

static uint16_t g_adc0Samples[SIGNAL_SAMPLE_COUNT] __attribute__((aligned(4)));
static uint16_t g_adc1Samples[SIGNAL_SAMPLE_COUNT] __attribute__((aligned(4)));
static q15_t g_fftInput[SIGNAL_SAMPLE_COUNT] __attribute__((aligned(4)));

/* The linker places these large scratch buffers in SRAM bank 1. */
static q15_t g_fftOutput[FFT_COMPLEX_COUNT]
    __attribute__((section(".bank1"), aligned(4)));
static q15_t g_window[FFT_SAMPLE_COUNT]
    __attribute__((section(".bank1"), aligned(4)));
static uint16_t g_histogram[ADC_CODE_COUNT]
    __attribute__((section(".bank1"), aligned(4)));

static uint32_t g_spectrumMagnitudes[SIGNAL_SPECTRUM_POINT_COUNT];

static arm_cfft_instance_q15 g_cfft;
static uint8_t g_cycleCount = 3U;

/* Per-frame ADC1-to-ADC0 mismatch model. */
static int32_t g_adc0Mean;
static int32_t g_adc1Mean;
static float g_adc1Gain = 1.0f;
static bool g_adc1GainValid;
static int32_t g_lastWaveMean;
static int32_t g_lastWaveMaxAbs;
static float g_lastFundamental;
static bool g_lastWaveValid;

/* Median filter history. */
static uint32_t g_vppHistory[SIGNAL_HISTORY_DEPTH];
static uint32_t g_rmsHistory[SIGNAL_HISTORY_DEPTH];
static uint32_t g_freqHistory[SIGNAL_HISTORY_DEPTH];
static uint8_t g_historyCount;
static uint16_t g_dmaRemaining0;
static uint16_t g_dmaRemaining1;

static int32_t clamp_adc_code(float value)
{
    if (value <= 0.0f) {
        return 0;
    }
    if (value >= (float) (ADC_CODE_COUNT - 1U)) {
        return (int32_t) (ADC_CODE_COUNT - 1U);
    }
    return (int32_t) (value + 0.5f);
}

/*
 * The ADC FIFO returns two 12-bit conversions in each 32-bit DMA word.  Which
 * half-word is the older result is easy to misinterpret, and a reversed pair
 * order turns a smooth sine into x1,x0,x3,x2... on the display.  Select the
 * order with the lower first-difference energy.  The input band ends at only
 * 0.06 Fs, so the chronological order is unambiguously smoother; the 20 %
 * margin prevents noise or a nearly-DC input from changing the order.
 */
static bool fifo_pairs_are_reversed(const uint16_t *samples)
{
    uint64_t asStored = 0U;
    uint64_t pairSwapped = 0U;
    uint32_t i;

    for (i = 1U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        int32_t storedDelta = (int32_t) samples[i] -
            (int32_t) samples[i - 1U];
        int32_t swappedDelta = (int32_t) samples[i ^ 1U] -
            (int32_t) samples[(i - 1U) ^ 1U];

        asStored += (uint64_t) ((int64_t) storedDelta * storedDelta);
        pairSwapped += (uint64_t) ((int64_t) swappedDelta * swappedDelta);
    }

    return (pairSwapped + (pairSwapped / 4U)) < asStored;
}

static void swap_fifo_pairs(uint16_t *samples)
{
    uint32_t i;

    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; i += 2U) {
        uint16_t temporary = samples[i];
        samples[i] = samples[i + 1U];
        samples[i + 1U] = temporary;
    }
}

static int32_t corrected_adc1_sample(uint32_t pair)
{
    float corrected = (float) g_adc0Mean +
        (((float) g_adc1Samples[pair] - (float) g_adc1Mean) *
            g_adc1Gain * SIGNAL_ADC1_GAIN_TRIM) +
        SIGNAL_ADC1_OFFSET_TRIM_COUNTS;

    if (pair > 0U) {
        float slope = (float) ((int32_t) g_adc0Samples[pair] -
            (int32_t) g_adc0Samples[pair - 1U]);
        corrected += SIGNAL_ADC1_TIME_TRIM_FRACTION * slope;
    }
    return clamp_adc_code(corrected);
}

/* CC0 triggers ADC0 first and CC1 triggers ADC1 exactly 150 ns later. */
static int32_t interleaved_sample(uint32_t index)
{
    uint32_t pair = index >> 1;

    if ((index & 1U) == 0U) {
        return (int32_t) g_adc0Samples[pair];
    }
    return corrected_adc1_sample(pair);
}

/* Estimate gain only.  Trigger timing is defined by hardware, not the signal. */
static void update_interleave_calibration(void)
{
    uint64_t energy0 = 0U;
    uint64_t energy1 = 0U;
    uint32_t i;

    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        int32_t x0 = (int32_t) g_adc0Samples[i] - g_adc0Mean;
        int32_t x1 = (int32_t) g_adc1Samples[i] - g_adc1Mean;
        energy0 += (uint64_t) ((int64_t) x0 * x0);
        energy1 += (uint64_t) ((int64_t) x1 * x1);
    }

    if ((energy0 > SIGNAL_SAMPLE_COUNT * 16U) &&
        (energy1 > SIGNAL_SAMPLE_COUNT * 16U)) {
        float gain = sqrtf((float) energy0 / (float) energy1);

        if (gain < ADC1_MIN_GAIN) {
            gain = ADC1_MIN_GAIN;
        } else if (gain > ADC1_MAX_GAIN) {
            gain = ADC1_MAX_GAIN;
        }
        if (!g_adc1GainValid) {
            g_adc1Gain = gain;
            g_adc1GainValid = true;
        } else {
            /* Suppress frame-to-frame breathing without slowing source changes:
             * the ratio should remain constant when the input amplitude moves. */
            g_adc1Gain = (0.875f * g_adc1Gain) + (0.125f * gain);
        }
    } else if (!g_adc1GainValid) {
        g_adc1Gain = 1.0f;
    }
}

static uint32_t bin_power(uint32_t bin)
{
    int32_t real = g_fftOutput[2U * bin];
    int32_t imag = g_fftOutput[2U * bin + 1U];
    return (uint32_t) ((int64_t) real * real + (int64_t) imag * imag);
}

static uint32_t isqrt_u32(uint32_t value)
{
    uint32_t result = 0U;
    uint32_t bit = 1UL << 30;

    while (bit > value) {
        bit >>= 2;
    }
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return result;
}

static uint32_t bin_magnitude(uint32_t bin)
{
    return isqrt_u32(bin_power(bin));
}

static uint32_t median3(uint32_t a, uint32_t b, uint32_t c)
{
    if (a > b) {
        uint32_t t = a;
        a = b;
        b = t;
    }
    if (b > c) {
        b = c;
    }
    return (a > b) ? a : b;
}

/*
 * Rolling median with a fast-reset rule: if the new sample differs from the
 * previous one by more than 25 %, the input really changed, so the history is
 * dropped and the new value is used immediately.  That keeps the reading
 * steady without breaking the 2 s response requirement.
 */
static uint32_t filter_value(uint32_t *history, uint32_t value)
{
    uint32_t i;

    if (g_historyCount != 0U) {
        uint32_t previous = history[0];
        uint32_t high = (previous > value) ? previous : value;
        uint32_t low = (previous > value) ? value : previous;

        if (high > (low + (low / 4U) + 2U)) {
            for (i = 0U; i < SIGNAL_HISTORY_DEPTH; ++i) {
                history[i] = value;
            }
            return value;
        }
    } else {
        for (i = 0U; i < SIGNAL_HISTORY_DEPTH; ++i) {
            history[i] = value;
        }
        return value;
    }

    for (i = SIGNAL_HISTORY_DEPTH - 1U; i > 0U; --i) {
        history[i] = history[i - 1U];
    }
    history[0] = value;
    return median3(history[0], history[1], history[2]);
}

/* Convert a raw value in 0.1 mV units through a bench-calibration line. */
static uint32_t calibrate_x10(float raw_x10, float scale, float offset_mV)
{
    float corrected = (raw_x10 * scale) + (offset_mV * 10.0f);

    if (corrected <= 0.0f) {
        return 0U;
    }
    return (uint32_t) (corrected + 0.5f);
}

/*
 * Three-point interpolation matched to the Hann window.  The old code fitted a
 * parabola to the power spectrum, which does not match any window shape and
 * carries a systematic bias.
 */
static float refine_bin_offset(uint32_t bin)
{
    float left = (float) bin_magnitude(bin - 1U);
    float middle = (float) bin_magnitude(bin);
    float right = (float) bin_magnitude(bin + 1U);
    float denominator = left + (2.0f * middle) + right;
    float delta = 0.0f;

    if (denominator > 1.0f) {
        delta = 2.0f * (right - left) / denominator;
    }
    /* The selected local maximum cannot be more than half a bin away.  The
     * clamp also prevents a noisy neighbour from producing a large correction. */
    if (delta > 0.5f) {
        delta = 0.5f;
    } else if (delta < -0.5f) {
        delta = -0.5f;
    }
    return delta;
}

static float refine_frequency(uint32_t bin)
{
    return ((float) bin + refine_bin_offset(bin)) * BIN_HZ;
}

/*
 * Independent frequency estimate for a clean periodic waveform.  A crossing
 * is accepted only after the signal has gone below the negative hysteresis
 * level, and all measured periods must agree within 20 %.  This makes the
 * estimate very reliable for a single sine and for harmonic sums that have one
 * rising crossing per fundamental period, while automatically falling back to
 * the CFFT for waveforms with several crossings per period.
 */
static bool estimate_time_frequency(int32_t mean, int32_t maxAbs,
    float *frequency)
{
    float previousCrossing = 0.0f;
    float periodSum = 0.0f;
    float shortestPeriod = (float) SIGNAL_SAMPLE_COUNT;
    float longestPeriod = 0.0f;
    float minimumPeriod = (float) SIGNAL_SAMPLE_RATE_HZ /
        (float) SIGNAL_BAND_MAX_HZ;
    float maximumPeriod = (float) SIGNAL_SAMPLE_RATE_HZ /
        (float) SIGNAL_BAND_MIN_HZ;
    uint32_t intervalCount = 0U;
    int32_t hysteresis = maxAbs / 6;
    int32_t previous = (int32_t) g_adc0Samples[0] - mean;
    bool armed = previous <= -hysteresis;
    uint32_t i;

    if ((frequency == NULL) || (maxAbs < 8)) {
        return false;
    }
    if (hysteresis < 3) {
        hysteresis = 3;
    }

    for (i = 1U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        int32_t current = (int32_t) g_adc0Samples[i] - mean;

        if (!armed) {
            if (current <= -hysteresis) {
                armed = true;
            }
        } else if ((previous < 0) && (current >= 0)) {
            int32_t delta = current - previous;

            if (delta > 0) {
                float crossing = (float) (i - 1U) +
                    ((float) -previous / (float) delta);

                if (intervalCount != 0U) {
                    float period = crossing - previousCrossing;

                    if ((period < (minimumPeriod * 0.90f)) ||
                        (period > (maximumPeriod * 1.10f))) {
                        return false;
                    }
                    periodSum += period;
                    if (period < shortestPeriod) {
                        shortestPeriod = period;
                    }
                    if (period > longestPeriod) {
                        longestPeriod = period;
                    }
                }
                previousCrossing = crossing;
                ++intervalCount;
                armed = false;
            }
        }
        previous = current;
    }

    /* intervalCount includes the first crossing, which has no preceding
     * interval. */
    if (intervalCount <= TIME_FREQ_MIN_INTERVALS) {
        return false;
    }
    --intervalCount;
    {
        float averagePeriod = periodSum / (float) intervalCount;
        float measuredFrequency;

        if ((longestPeriod - shortestPeriod) >
            (TIME_FREQ_MAX_SPREAD * averagePeriod)) {
            return false;
        }
        measuredFrequency = (float) SIGNAL_SAMPLE_RATE_HZ / averagePeriod;
        if ((measuredFrequency < (float) SIGNAL_BAND_MIN_HZ) ||
            (measuredFrequency > (float) SIGNAL_BAND_MAX_HZ)) {
            return false;
        }
        *frequency = measuredFrequency;
    }
    return true;
}

/*
 * Recover the sine peak amplitude from one Hann-windowed RFFT peak.
 *
 * CMSIS scales a 4096-point Q15 CFFT by 1/4096.  A bin-centred real sine passed
 * through the periodic Hann window therefore has a peak-bin magnitude of A/4.
 * For a fractional-bin offset d, sin(pi*d)/(pi*d*(1-d*d)) is the Hann
 * coherent-gain loss.  Correcting that loss avoids three slow 8192-sample
 * floating-point Goertzel passes and, crucially, measures each harmonic at its
 * own observed peak instead of at an error-multiplied f0 * order estimate.
 */
static float fft_amplitude_counts(uint32_t bin, float normalizeScale)
{
    float delta = refine_bin_offset(bin);
    float scallop = 1.0f;

    if (fabsf(delta) > 0.0001f) {
        float angle = PI_F * delta;
        scallop = fabsf(sinf(angle) /
            (angle * (1.0f - (delta * delta))));
    }
    if (scallop < 0.5f) {
        scallop = 0.5f;
    }
    return (4.0f * (float) bin_magnitude(bin) * normalizeScale) / scallop;
}

/* Use the strongest cleaned ADC0 line as the primary frequency.  Sub-harmonic
 * inference is deliberately deferred until several real component peaks can
 * support it; choosing the first lower line allowed board spurs to masquerade
 * as the fundamental. */
static uint32_t find_fundamental_bin(uint32_t strongestBin,
    uint32_t strongestPower)
{
    (void) strongestPower;
    return strongestBin;
}

static float smoothed_wave_sample(int32_t index, int32_t mean)
{
    int32_t previousIndex = index - 1;
    int32_t nextIndex = index + 1;

    if (index < 0) {
        index = 0;
    } else if (index >= (int32_t) SIGNAL_SAMPLE_COUNT) {
        index = (int32_t) SIGNAL_SAMPLE_COUNT - 1;
    }
    if (previousIndex < 0) {
        previousIndex = 0;
    }
    if (nextIndex >= (int32_t) SIGNAL_SAMPLE_COUNT) {
        nextIndex = (int32_t) SIGNAL_SAMPLE_COUNT - 1;
    }
    return (0.25f * (float) g_adc0Samples[previousIndex]) +
        (0.50f * (float) g_adc0Samples[index]) +
        (0.25f * (float) g_adc0Samples[nextIndex]) - (float) mean;
}

static void build_waveform(SignalMeasurement *result, int32_t mean,
    int32_t maxAbs, float fundamental)
{
    float segmentLength;
    float step;
    uint32_t start = 0U;
    int32_t hysteresis;
    uint32_t i;
    bool armed = false;

    if (fundamental < 1.0f) {
        fundamental = (float) SIGNAL_BAND_MIN_HZ;
    }

    /*
     * The old code clamped the window to at least 400 samples, so at 200 kHz
     * (only 60 samples for three cycles) it drew roughly twenty cycles instead
     * of three.  Interpolating between samples instead of clamping shows the
     * requested number of cycles at any frequency in band.
     */
    segmentLength = ((float) SIGNAL_SAMPLE_RATE_HZ * (float) g_cycleCount) /
        fundamental;
    if (segmentLength < 2.0f) {
        segmentLength = 2.0f;
    }
    if (segmentLength > (float) (SIGNAL_SAMPLE_COUNT - 2U)) {
        segmentLength = (float) (SIGNAL_SAMPLE_COUNT - 2U);
    }

    /* Rising-edge trigger with hysteresis so the trace does not jitter
     * horizontally from frame to frame. */
    hysteresis = maxAbs / 8;
    if (hysteresis < 1) {
        hysteresis = 1;
    }
    for (i = 1U;
         ((float) i + segmentLength) < (float) (SIGNAL_SAMPLE_COUNT - 1U);
         ++i) {
        int32_t value = (int32_t) smoothed_wave_sample((int32_t) i, mean);
        if (!armed) {
            if (value < -hysteresis) {
                armed = true;
            }
        } else if (value >= 0) {
            start = i;
            break;
        }
    }

    step = segmentLength / (float) (SIGNAL_WAVE_POINT_COUNT - 1U);

    for (i = 0U; i < SIGNAL_WAVE_POINT_COUNT; ++i) {
        float position = (float) start + ((float) i * step);
        uint32_t index = (uint32_t) position;
        float fraction = position - (float) index;
        float p0;
        float p1;
        float p2;
        float p3;
        float fractionSquared;
        float fractionCubed;
        float centered;
        int32_t display;

        if ((index + 1U) >= SIGNAL_SAMPLE_COUNT) {
            index = SIGNAL_SAMPLE_COUNT - 2U;
            fraction = 1.0f;
        }
        p0 = smoothed_wave_sample((int32_t) index - 1, mean);
        p1 = smoothed_wave_sample((int32_t) index, mean);
        p2 = smoothed_wave_sample((int32_t) index + 1, mean);
        p3 = smoothed_wave_sample((int32_t) index + 2, mean);
        fractionSquared = fraction * fraction;
        fractionCubed = fractionSquared * fraction;
        centered = 0.5f * ((2.0f * p1) + ((-p0 + p2) * fraction) +
            (((2.0f * p0) - (5.0f * p1) + (4.0f * p2) - p3) *
                fractionSquared) +
            ((-p0 + (3.0f * p1) - (3.0f * p2) + p3) *
                fractionCubed));

        display = (int32_t) SIGNAL_WAVE_CENTER;
        if (maxAbs > 0) {
            display += (int32_t) ((centered * (float) SIGNAL_WAVE_AMPLITUDE) /
                (float) maxAbs);
        }
        if (display < 0) {
            display = 0;
        } else if (display > (int32_t) SIGNAL_WAVE_MAX_VALUE) {
            display = (int32_t) SIGNAL_WAVE_MAX_VALUE;
        }
        result->waveform[i] = (uint8_t) display;
    }
}

static void build_spectrum(SignalMeasurement *result)
{
    uint32_t maxMagnitude = 1U;
    uint32_t x;

    for (x = 0U; x < SIGNAL_SPECTRUM_POINT_COUNT; ++x) {
        uint32_t firstBin = 1U + ((x * (FFT_LAST_BIN - 1U)) /
            SIGNAL_SPECTRUM_POINT_COUNT);
        uint32_t lastBin = 1U + (((x + 1U) * (FFT_LAST_BIN - 1U)) /
            SIGNAL_SPECTRUM_POINT_COUNT);
        uint32_t maxPower = 0U;
        uint32_t k;

        if (lastBin <= firstBin) {
            lastBin = firstBin + 1U;
        }
        for (k = firstBin; k < lastBin; ++k) {
            uint32_t power = bin_power(k);
            if (power > maxPower) {
                maxPower = power;
            }
        }
        g_spectrumMagnitudes[x] = isqrt_u32(maxPower);
        if (g_spectrumMagnitudes[x] > maxMagnitude) {
            maxMagnitude = g_spectrumMagnitudes[x];
        }
    }

    for (x = 0U; x < SIGNAL_SPECTRUM_POINT_COUNT; ++x) {
        result->spectrum[x] = (uint8_t) ((g_spectrumMagnitudes[x] *
            SIGNAL_WAVE_MAX_VALUE) / maxMagnitude);
    }
}

bool SignalMeasurement_init(void)
{
    uint32_t i;

    /*
     * Hann window, built once at start-up.  Replaces the triangular window:
     * lower side lobes and, more importantly, a well defined three-point
     * interpolation formula for frequency.
     */
    for (i = 0U; i < FFT_SAMPLE_COUNT; ++i) {
        float value = 0.5f * (1.0f - cosf((TWO_PI_F * (float) i) /
            (float) FFT_SAMPLE_COUNT));
        g_window[i] = (q15_t) ((value * 32767.0f) + 0.5f);
    }

    SignalMeasurement_resetHistory();

    DL_DMA_setSrcAddr(DMA, SIGNAL_ADC0_DMA_CHAN_ID,
        (uint32_t) DL_ADC12_getFIFOAddress(SIGNAL_ADC0_INST));
    DL_DMA_setSrcAddr(DMA, SIGNAL_ADC1_DMA_CHAN_ID,
        (uint32_t) DL_ADC12_getFIFOAddress(SIGNAL_ADC1_INST));

    /* SysConfig assigns the ADC channel pins but SDK 2.08 does not emit their
     * analog IOMUX calls for this configuration.  Set them explicitly here;
     * PF=UNCONNECTED is the required digital-disconnect state for ADC input. */
    DL_GPIO_initPeripheralAnalogFunction(GPIO_SIGNAL_ADC0_IOMUX_C0);
    DL_GPIO_initPeripheralAnalogFunction(GPIO_SIGNAL_ADC1_IOMUX_C8);

    /* Use two compare events inside the period.  Unlike ZERO, both occur only
     * after the counter starts, so the first sample and order are deterministic. */
    DL_TimerG_setCaptureCompareCtl(SIGNAL_TRIGGER_TIMER_INST,
        DL_TIMER_CC_MODE_COMPARE,
        DL_TIMER_CC_ZCOND_NONE | DL_TIMER_CC_ACOND_TIMCLK |
            DL_TIMER_CC_LCOND_NONE | DL_TIMER_CC_CCOND_NOCAPTURE,
        DL_TIMER_CC_0_INDEX);
    DL_TimerG_setCaptureCompareValue(SIGNAL_TRIGGER_TIMER_INST,
        SIGNAL_TRIGGER_CC0_TICKS, DL_TIMER_CC_0_INDEX);
    DL_TimerG_setCaptureCompareCtl(SIGNAL_TRIGGER_TIMER_INST,
        DL_TIMER_CC_MODE_COMPARE,
        DL_TIMER_CC_ZCOND_NONE | DL_TIMER_CC_ACOND_TIMCLK |
            DL_TIMER_CC_LCOND_NONE | DL_TIMER_CC_CCOND_NOCAPTURE,
        DL_TIMER_CC_1_INDEX);
    DL_TimerG_setCaptureCompareValue(SIGNAL_TRIGGER_TIMER_INST,
        SIGNAL_TRIGGER_CC1_TICKS, DL_TIMER_CC_1_INDEX);

    return arm_cfft_init_4096_q15(&g_cfft) == ARM_MATH_SUCCESS;
}

void SignalMeasurement_resetHistory(void)
{
    g_historyCount = 0U;
    g_adc1GainValid = false;
    g_lastWaveValid = false;
}

bool SignalMeasurement_capture(void)
{
    uint32_t timeout = CAPTURE_TIMEOUT_LOOPS;

    DL_TimerG_stopCounter(SIGNAL_TRIGGER_TIMER_INST);
    DL_ADC12_disableConversions(SIGNAL_ADC0_INST);
    DL_ADC12_disableConversions(SIGNAL_ADC1_INST);
    DL_DMA_disableChannel(DMA, SIGNAL_ADC0_DMA_CHAN_ID);
    DL_DMA_disableChannel(DMA, SIGNAL_ADC1_DMA_CHAN_ID);
    DL_TimerG_setTimerCount(SIGNAL_TRIGGER_TIMER_INST, 0U);

    DL_DMA_setDestAddr(DMA, SIGNAL_ADC0_DMA_CHAN_ID,
        (uint32_t) g_adc0Samples);
    DL_DMA_setTransferSize(DMA, SIGNAL_ADC0_DMA_CHAN_ID,
        SIGNAL_SAMPLE_COUNT / 2U);
    DL_DMA_setDestAddr(DMA, SIGNAL_ADC1_DMA_CHAN_ID,
        (uint32_t) g_adc1Samples);
    DL_DMA_setTransferSize(DMA, SIGNAL_ADC1_DMA_CHAN_ID,
        SIGNAL_SAMPLE_COUNT / 2U);
    DL_ADC12_clearDMATriggerStatus(SIGNAL_ADC0_INST,
        DL_ADC12_DMA_MEM1_RESULT_LOADED);
    DL_ADC12_clearDMATriggerStatus(SIGNAL_ADC1_INST,
        DL_ADC12_DMA_MEM1_RESULT_LOADED);
    DL_DMA_enableChannel(DMA, SIGNAL_ADC0_DMA_CHAN_ID);
    DL_DMA_enableChannel(DMA, SIGNAL_ADC1_DMA_CHAN_ID);
    DL_ADC12_enableDMA(SIGNAL_ADC0_INST);
    DL_ADC12_enableDMA(SIGNAL_ADC1_INST);
    DL_ADC12_enableConversions(SIGNAL_ADC0_INST);
    DL_ADC12_enableConversions(SIGNAL_ADC1_INST);

    DL_TimerG_startCounter(SIGNAL_TRIGGER_TIMER_INST);

    while (((DL_DMA_getTransferSize(DMA, SIGNAL_ADC0_DMA_CHAN_ID) != 0U) ||
               (DL_DMA_getTransferSize(DMA, SIGNAL_ADC1_DMA_CHAN_ID) != 0U)) &&
        (timeout > 0U)) {
        --timeout;
        __NOP();
    }

    DL_TimerG_stopCounter(SIGNAL_TRIGGER_TIMER_INST);
    DL_ADC12_disableConversions(SIGNAL_ADC0_INST);
    DL_ADC12_disableConversions(SIGNAL_ADC1_INST);
    g_dmaRemaining0 = 2U *
        DL_DMA_getTransferSize(DMA, SIGNAL_ADC0_DMA_CHAN_ID);
    g_dmaRemaining1 = 2U *
        DL_DMA_getTransferSize(DMA, SIGNAL_ADC1_DMA_CHAN_ID);
    DL_DMA_disableChannel(DMA, SIGNAL_ADC0_DMA_CHAN_ID);
    DL_DMA_disableChannel(DMA, SIGNAL_ADC1_DMA_CHAN_ID);
    return (g_dmaRemaining0 == 0U) && (g_dmaRemaining1 == 0U);
}

void SignalMeasurement_getDmaRemaining(uint16_t *adc0, uint16_t *adc1)
{
    if (adc0 != NULL) {
        *adc0 = g_dmaRemaining0;
    }
    if (adc1 != NULL) {
        *adc1 = g_dmaRemaining1;
    }
}

bool SignalMeasurement_analyze(SignalMeasurement *result)
{
    uint64_t sum0 = 0U;
    uint64_t sum1 = 0U;
    uint64_t cleanSum = 0U;
    uint64_t sumSquares = 0U;
    int32_t mean;
    int32_t glitchThreshold;
    int32_t lowCode = 0;
    int32_t highCode = (int32_t) (ADC_CODE_COUNT - 1U);
    int32_t maxAbs;
    uint32_t maxBin = FFT_FIRST_BIN;
    uint32_t maxPower = 0U;
    uint32_t fundamentalBin;
    float fundamental;
    float timeFundamental;
    float normalizeScale;
    float measuredLow;
    float measuredHigh;
    float vppCounts;
    float componentAmplitude[SIGNAL_MAX_HARMONIC_ORDER];
    float componentFrequency[SIGNAL_MAX_HARMONIC_ORDER];
    uint32_t componentPower[SIGNAL_MAX_HARMONIC_ORDER];
    uint16_t componentBin[SIGNAL_MAX_HARMONIC_ORDER];
    bool selectedComponent[SIGNAL_MAX_HARMONIC_ORDER];
    float mvPerCount = SIGNAL_ADC_REFERENCE_MV /
        (ADC_FULL_SCALE_COUNTS * SIGNAL_FRONTEND_GAIN);
    uint32_t stored = 0U;
    uint32_t accumulated;
    uint32_t order;
    uint32_t i;

    if (result == NULL) {
        return false;
    }

    /* Record both ADC means.  ADC1 remains captured for hardware diagnostics,
     * while scored values and the waveform use the verified ADC0 sequence. */
    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        g_adc0Samples[i] &= 0x0FFFU;
        g_adc1Samples[i] &= 0x0FFFU;
        sum0 += g_adc0Samples[i];
        sum1 += g_adc1Samples[i];
    }
    if (fifo_pairs_are_reversed(g_adc0Samples)) {
        /* Both ADC FIFOs use the same packing convention.  Keep their sample
         * indices aligned if the low/high half-words need reversing. */
        swap_fifo_pairs(g_adc0Samples);
        swap_fifo_pairs(g_adc1Samples);
    }
    g_adc0Mean = (int32_t) ((sum0 + (SIGNAL_SAMPLE_COUNT / 2U)) /
        SIGNAL_SAMPLE_COUNT);
    g_adc1Mean = (int32_t) ((sum1 + (SIGNAL_SAMPLE_COUNT / 2U)) /
        SIGNAL_SAMPLE_COUNT);
    mean = g_adc0Mean;
    update_interleave_calibration();

    /*
     * Question 1 explicitly asks for true RMS in the time domain.  Compute it
     * directly from every acquired sample after removing the DC bias.  A
     * 64-bit accumulator is required: 8192 full-scale 12-bit squares do not
     * fit in 32 bits.  This deliberately does not depend on which spectral
     * components the FFT manages to identify.
     */
    /*
     * Measure from ADC0 alone.
     *
     * A dual-ADC stream carries the offset, gain and aperture-time mismatch of
     * two physically separate ADCs sampling two pins tied together on the
     * board.  ADC0 on its own is a clean,
     * uniformly sampled record, and at 3.333 MSPS it still gives more than 16
     * samples per cycle at the 200 kHz band edge - ample for these statistics.
     *
     * The displayed waveform also stays on ADC0 until bench measurements prove
     * that the two channel paths are aligned.
     */
    /* Estimate the normal signal scale first, then replace only an isolated
     * point that disagrees with both neighbours and their linear prediction.
     * A <=200 kHz sum of sines is smooth at 3.333 MSPS; this condition leaves
     * valid peaks intact but prevents occasional ADC/FIFO spikes from moving
     * Vpp by tens of millivolts or becoming the largest FFT line. */
    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        int32_t centered = (int32_t) g_adc0Samples[i] - mean;
        sumSquares += (uint64_t) ((int64_t) centered * centered);
    }
    glitchThreshold = (int32_t) (sqrtf((float) sumSquares /
        (float) SIGNAL_SAMPLE_COUNT) / 3.0f);
    if (glitchThreshold < 12) {
        glitchThreshold = 12;
    }

    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        int32_t sample = (int32_t) g_adc0Samples[i];

        if ((i > 0U) && ((i + 1U) < SIGNAL_SAMPLE_COUNT)) {
            int32_t previous = (int32_t) g_adc0Samples[i - 1U];
            int32_t next = (int32_t) g_adc0Samples[i + 1U];
            int32_t predicted = (previous + next + 1) / 2;

            if ((abs(sample - predicted) > glitchThreshold) &&
                (abs(sample - previous) > glitchThreshold) &&
                (abs(sample - next) > glitchThreshold)) {
                sample = predicted;
            }
        }
        g_fftInput[i] = (q15_t) sample;
        g_adc0Samples[i] = (uint16_t) sample;
        cleanSum += (uint32_t) sample;
    }
    mean = (int32_t) ((cleanSum + (SIGNAL_SAMPLE_COUNT / 2U)) /
        SIGNAL_SAMPLE_COUNT);

    sumSquares = 0U;
    memset(g_histogram, 0, sizeof(g_histogram));
    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        int32_t sample = (int32_t) g_fftInput[i];
        int32_t centered = sample - mean;
        sumSquares += (uint64_t) ((int64_t) centered * centered);
        ++g_histogram[sample];
    }

    /* Robust peak detection: walk in from both tails of the histogram. */
    accumulated = 0U;
    for (i = 0U; i < ADC_CODE_COUNT; ++i) {
        accumulated += g_histogram[i];
        if (accumulated > VPP_TAIL_SAMPLES) {
            lowCode = (int32_t) i;
            break;
        }
    }
    accumulated = 0U;
    for (i = ADC_CODE_COUNT; i > 0U; --i) {
        accumulated += g_histogram[i - 1U];
        if (accumulated > VPP_TAIL_SAMPLES) {
            highCode = (int32_t) (i - 1U);
            break;
        }
    }

    /* More than the rejected tail at either rail means the waveform is
     * clipped.  Refuse to publish plausible-looking measurements from it. */
    if ((lowCode < (int32_t) ADC_CLIP_MARGIN_COUNTS) ||
        (highCode > (int32_t) (ADC_CODE_COUNT - 1U - ADC_CLIP_MARGIN_COUNTS))) {
        return false;
    }

    maxAbs = ((mean - lowCode) > (highCode - mean)) ? (mean - lowCode) :
        (highCode - mean);
    if (maxAbs <= 0) {
        return false;
    }

    normalizeScale = (float) maxAbs / (float) FFT_INPUT_PEAK;

    /* CMSIS fixed-point RFFT produces input-level-dependent mirror peaks on
     * Cortex-M0.  Use the proven Q15 CFFT path instead: decimate the 3.333 MSPS
     * ADC0 record by two, put the real data in even slots and zero the imaginary
     * slots.  1.6667 MSPS / 4096 retains the original 406.9 Hz bin spacing. */
    for (i = 0U; i < FFT_SAMPLE_COUNT; ++i) {
        int32_t centered = (int32_t) g_fftInput[2U * i] - mean;
        int32_t normalized = (centered * FFT_INPUT_PEAK) / maxAbs;

        if (normalized > 32767L) {
            normalized = 32767L;
        } else if (normalized < -32767L) {
            normalized = -32767L;
        }
        g_fftOutput[2U * i] = (q15_t) ((normalized *
            (int32_t) g_window[i]) / 32767L);
        g_fftOutput[2U * i + 1U] = 0;
    }

    arm_cfft_q15(&g_cfft, g_fftOutput, 0U, 1U);

    for (i = FFT_FIRST_BIN; i <= FFT_LAST_BIN; ++i) {
        uint32_t power = bin_power(i);
        if (power > maxPower) {
            maxPower = power;
            maxBin = i;
        }
    }
    if (maxPower == 0U) {
        return false;
    }

    fundamentalBin = find_fundamental_bin(maxBin, maxPower);
    fundamental = refine_frequency(fundamentalBin);
    if (estimate_time_frequency(mean, maxAbs, &timeFundamental)) {
        fundamental = timeFundamental;
    }

    /*
     * Harmonic scan.  The task statement's own example is fundamental plus 3rd
     * plus 4th harmonic, so searching only orders 1..3 misses components that
     * carry marks.  Each valid order is associated with its nearest FFT peak.
     */
    for (order = 0U; order < SIGNAL_MAX_HARMONIC_ORDER; ++order) {
        componentAmplitude[order] = 0.0f;
        componentFrequency[order] = 0.0f;
        componentPower[order] = 0U;
        componentBin[order] = 0U;
        selectedComponent[order] = false;
    }

    /* The signal contains at most three components.  Rank candidates before
     * applying the fractional-bin frequency and amplitude correction so small
     * leakage/noise peaks cannot occupy a displayed component slot. */
    for (order = 1U; order <= SIGNAL_MAX_HARMONIC_ORDER; ++order) {
        float frequency = fundamental * (float) order;
        uint32_t bin;
        uint32_t peakBin;

        if (frequency > (float) SIGNAL_BAND_MAX_HZ) {
            break;
        }
        bin = (uint32_t) ((frequency / BIN_HZ) + 0.5f);
        /* The nearest FFT-bin centre may lie just outside the requested closed
         * frequency interval.  The frequency itself was range-checked above;
         * only reject bins whose +/-1 interpolation neighbours are unsafe. */
        if ((bin == 0U) || ((bin + 1U) >= (FFT_SAMPLE_COUNT / 2U))) {
            continue;
        }
        peakBin = bin;
        if (bin_power(bin + 1U) > bin_power(peakBin)) {
            peakBin = bin + 1U;
        }
        if (bin_power(bin - 1U) > bin_power(peakBin)) {
            peakBin = bin - 1U;
        }
        /* Skip orders that are clearly buried in the noise floor. */
        if (bin_power(peakBin) < (maxPower / 4096U)) {
            continue;
        }
        componentPower[order - 1U] = bin_power(peakBin);
        componentBin[order - 1U] = (uint16_t) peakBin;
    }
    for (stored = 0U; stored < 3U; ++stored) {
        uint32_t bestOrder = SIGNAL_MAX_HARMONIC_ORDER;
        uint32_t bestPower = 0U;

        for (order = 0U; order < SIGNAL_MAX_HARMONIC_ORDER; ++order) {
            if (!selectedComponent[order] &&
                (componentPower[order] > bestPower)) {
                bestPower = componentPower[order];
                bestOrder = order;
            }
        }
        if (bestPower == 0U) {
            break;
        }
        selectedComponent[bestOrder] = true;
    }
    for (order = 1U; order <= SIGNAL_MAX_HARMONIC_ORDER; ++order) {
        if (selectedComponent[order - 1U]) {
            uint32_t peakBin = componentBin[order - 1U];
            componentFrequency[order - 1U] = refine_frequency(peakBin);
            componentAmplitude[order - 1U] = fft_amplitude_counts(
                peakBin, normalizeScale);
        }
    }
    stored = 0U;

    /* Reuse the proven single-channel estimator: rejecting 0.2% at each end
     * removes isolated noise spikes without assuming a sinusoidal peak shape. */
    measuredLow = (float) lowCode;
    measuredHigh = (float) highCode;
    vppCounts = (float) (highCode - lowCode);

    /* Apply three independent amplitude calibrations. */
    {
        float rmsCounts = sqrtf((float) sumSquares /
            (float) SIGNAL_SAMPLE_COUNT);
        uint32_t vppRaw = calibrate_x10(
            vppCounts * mvPerCount * 10.0f,
            SIGNAL_VPP_CAL_SCALE, SIGNAL_VPP_CAL_OFFSET_MV);
        uint32_t rmsRaw = calibrate_x10(rmsCounts * mvPerCount * 10.0f,
            SIGNAL_RMS_CAL_SCALE, SIGNAL_RMS_CAL_OFFSET_MV);
        uint32_t freqRaw = (uint32_t) (fundamental + 0.5f);

        result->vpp_mv_x10 = filter_value(g_vppHistory, vppRaw);
        result->rms_mv_x10 = filter_value(g_rmsHistory, rmsRaw);
        result->fundamental_hz = filter_value(g_freqHistory, freqRaw);
        if (g_historyCount < SIGNAL_HISTORY_DEPTH) {
            ++g_historyCount;
        }
    }

    result->cycle_count = g_cycleCount;

    /* Report the three largest components present, lowest order first. */
    for (order = 1U; (order <= SIGNAL_MAX_HARMONIC_ORDER) && (stored < 3U);
         ++order) {
        uint32_t amplitude = calibrate_x10(
            componentAmplitude[order - 1U] * mvPerCount * 10.0f,
            SIGNAL_COMPONENT_CAL_SCALE, SIGNAL_COMPONENT_CAL_OFFSET_MV);

        if (amplitude >= COMPONENT_MIN_MV_X10) {
            result->harmonic_mv_x10[stored] = amplitude;
            result->harmonic_hz[stored] = (uint32_t)
                (componentFrequency[order - 1U] + 0.5f);
            result->harmonic_order[stored] = (uint8_t) order;
            result->harmonic_present[stored] = true;
            ++stored;
        }
    }
    for (i = stored; i < 3U; ++i) {
        result->harmonic_mv_x10[i] = 0U;
        result->harmonic_hz[i] = 0U;
        result->harmonic_order[i] = 0U;
        result->harmonic_present[i] = false;
    }

    {
        int32_t displayMaxAbs = (int32_t) ceilf(fmaxf(
            (float) mean - measuredLow, measuredHigh - (float) mean));
        if (displayMaxAbs < 1) {
            displayMaxAbs = maxAbs;
        }
        build_waveform(result, mean, displayMaxAbs, fundamental);
        g_lastWaveMean = mean;
        g_lastWaveMaxAbs = displayMaxAbs;
        g_lastFundamental = fundamental;
        g_lastWaveValid = true;
    }
    build_spectrum(result);
    return true;
}

bool SignalMeasurement_rebuildWaveform(SignalMeasurement *result)
{
    if ((result == NULL) || !g_lastWaveValid) {
        return false;
    }
    result->cycle_count = g_cycleCount;
    build_waveform(result, g_lastWaveMean, g_lastWaveMaxAbs,
        g_lastFundamental);
    return true;
}

void SignalMeasurement_setCycleCount(uint8_t cycles)
{
    if ((cycles == 1U) || (cycles == 3U)) {
        g_cycleCount = cycles;
    }
}

const uint16_t *SignalMeasurement_samples(void)
{
    return g_adc0Samples;
}

const uint16_t *SignalMeasurement_samples1(void)
{
    return g_adc1Samples;
}

/*
 * Bring-up helper: average the two raw buffers straight after a capture,
 * before any interleaving or scaling.  This is the single most informative
 * number while the analog chain is being brought up.
 *   near 2048        -> bias and ADC input path are working
 *   near 0 or 4095   -> pin not in analog mode, or bias/front-end wrong
 *   0 and unchanging -> the DMA never wrote anything
 */
void SignalMeasurement_getRawMeans(uint16_t *adc0, uint16_t *adc1)
{
    uint32_t sum0 = 0U;
    uint32_t sum1 = 0U;
    uint32_t i;
    const uint32_t count = 256U;

    for (i = 0U; i < count; ++i) {
        sum0 += (uint32_t) (g_adc0Samples[i] & 0x0FFFU);
        sum1 += (uint32_t) (g_adc1Samples[i] & 0x0FFFU);
    }
    if (adc0 != NULL) {
        *adc0 = (uint16_t) (sum0 / count);
    }
    if (adc1 != NULL) {
        *adc1 = (uint16_t) (sum1 / count);
    }
}

void SignalMeasurement_getRawRanges(uint16_t *min0, uint16_t *max0,
    uint16_t *min1, uint16_t *max1)
{
    uint16_t low0 = 0x0FFFU;
    uint16_t high0 = 0U;
    uint16_t low1 = 0x0FFFU;
    uint16_t high1 = 0U;
    uint32_t i;

    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        uint16_t value0 = g_adc0Samples[i] & 0x0FFFU;
        uint16_t value1 = g_adc1Samples[i] & 0x0FFFU;
        if (value0 < low0) {
            low0 = value0;
        }
        if (value0 > high0) {
            high0 = value0;
        }
        if (value1 < low1) {
            low1 = value1;
        }
        if (value1 > high1) {
            high1 = value1;
        }
    }
    if (min0 != NULL) {
        *min0 = low0;
    }
    if (max0 != NULL) {
        *max0 = high0;
    }
    if (min1 != NULL) {
        *min1 = low1;
    }
    if (max1 != NULL) {
        *max1 = high1;
    }
}
