/*
 * Single-channel (ADC0 only) signal measurement.
 * Drop-in replacement for the dual-ADC interleaved version.
 */
#include "signal_measurement.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "arm_math.h"
#include "ti_msp_dl_config.h"

#define FFT_OUTPUT_COUNT      (SIGNAL_SAMPLE_COUNT * 2U)
#define FFT_INPUT_PEAK        (30000L)
#define CAPTURE_TIMEOUT_LOOPS (20000000UL)
#define COMPONENT_MIN_MV_X10  (15U)
#define TWO_PI_F              (6.2831853071795864769f)
#define ADC_CODE_COUNT        (4096U)
#define ADC_FULL_SCALE_COUNTS (4096.0f)

#define BIN_HZ ((float) SIGNAL_SAMPLE_RATE_HZ / (float) SIGNAL_SAMPLE_COUNT)
#define FFT_FIRST_BIN \
    ((SIGNAL_BAND_MIN_HZ * SIGNAL_SAMPLE_COUNT + SIGNAL_SAMPLE_RATE_HZ - 1U) / \
        SIGNAL_SAMPLE_RATE_HZ)
#define FFT_LAST_BIN \
    ((SIGNAL_BAND_MAX_HZ * SIGNAL_SAMPLE_COUNT) / SIGNAL_SAMPLE_RATE_HZ)

/* Vpp comes from a 0.2 % quantile instead of the raw min/max: the extreme value
 * of 8192 noisy samples is biased high and never low.  For a sine that quantile
 * sits at 0.99998 of the true peak, so spikes are rejected essentially for
 * free. */
#define VPP_TAIL_SAMPLES (SIGNAL_SAMPLE_COUNT / 500U)

/*
 * The trigger rate is set entirely by the TIMG0 period from SysConfig, so it is
 * derived here rather than duplicated.  TIMG0 runs from the 40 MHz ULPCLK
 * domain, one tick = 25 ns.
 */
#define SIGNAL_TIMER_TICK_HZ      (40000000UL)
#define SIGNAL_TIMER_PERIOD_TICKS (SIGNAL_TRIGGER_TIMER_INST_LOAD_VALUE + 1U)
#define SIGNAL_ACTUAL_RATE_HZ \
    (SIGNAL_TIMER_TICK_HZ / SIGNAL_TIMER_PERIOD_TICKS)

/* Trigger in the middle of the period; any tick inside it works. */
#define SIGNAL_TRIGGER_CC0_TICKS (SIGNAL_TIMER_PERIOD_TICKS / 2U)

/* Catch a header/SysConfig mismatch at build time instead of silently
 * scaling every frequency reading.  1 % tolerance covers the rounding in
 * SIGNAL_SAMPLE_RATE_HZ. */
#if (SIGNAL_SAMPLE_RATE_HZ > (SIGNAL_ACTUAL_RATE_HZ + (SIGNAL_ACTUAL_RATE_HZ / 100U))) || \
    (SIGNAL_SAMPLE_RATE_HZ < (SIGNAL_ACTUAL_RATE_HZ - (SIGNAL_ACTUAL_RATE_HZ / 100U)))
#error "SIGNAL_SAMPLE_RATE_HZ does not match the TIMG0 period in SysConfig"
#endif

static uint16_t g_adcSamples[SIGNAL_SAMPLE_COUNT] __attribute__((aligned(4)));
static q15_t g_fftInput[SIGNAL_SAMPLE_COUNT] __attribute__((aligned(4)));

/* The linker places these large scratch buffers in SRAM bank 1. */
static q15_t g_fftOutput[FFT_OUTPUT_COUNT]
    __attribute__((section(".bank1"), aligned(4)));
static q15_t g_window[SIGNAL_SAMPLE_COUNT]
    __attribute__((section(".bank1"), aligned(4)));
static uint16_t g_histogram[ADC_CODE_COUNT]
    __attribute__((section(".bank1"), aligned(4)));

static uint32_t g_spectrumMagnitudes[SIGNAL_SPECTRUM_POINT_COUNT];

static arm_rfft_instance_q15 g_rfft;
static uint8_t g_cycleCount = 3U;
static float g_windowSum = 1.0f;
static int32_t g_mean;

static uint32_t g_vppHistory[SIGNAL_HISTORY_DEPTH];
static uint32_t g_rmsHistory[SIGNAL_HISTORY_DEPTH];
static uint32_t g_freqHistory[SIGNAL_HISTORY_DEPTH];
static uint8_t g_historyCount;
static uint16_t g_dmaRemaining;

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

/* Rolling median with fast reset: a change of more than 25 % is treated as a
 * real change of input, so the reading still settles well inside 2 s. */
static uint32_t filter_value(uint32_t *history, uint32_t value)
{
    uint32_t i;

    if (g_historyCount == 0U) {
        for (i = 0U; i < SIGNAL_HISTORY_DEPTH; ++i) {
            history[i] = value;
        }
        return value;
    }

    {
        uint32_t previous = history[0];
        uint32_t high = (previous > value) ? previous : value;
        uint32_t low = (previous > value) ? value : previous;

        if (high > (low + (low / 4U) + 2U)) {
            for (i = 0U; i < SIGNAL_HISTORY_DEPTH; ++i) {
                history[i] = value;
            }
            return value;
        }
    }

    for (i = SIGNAL_HISTORY_DEPTH - 1U; i > 0U; --i) {
        history[i] = history[i - 1U];
    }
    history[0] = value;
    return median3(history[0], history[1], history[2]);
}

static uint32_t calibrate_x10(float raw_x10, float scale, float offset_mV)
{
    float corrected = (raw_x10 * scale) + (offset_mV * 10.0f);

    if (corrected <= 0.0f) {
        return 0U;
    }
    return (uint32_t) (corrected + 0.5f);
}

/* Three-point interpolation matched to the Hann window. */
static float refine_frequency(uint32_t bin)
{
    float left = (float) bin_magnitude(bin - 1U);
    float middle = (float) bin_magnitude(bin);
    float right = (float) bin_magnitude(bin + 1U);
    float denominator = left + (2.0f * middle) + right;
    float delta = 0.0f;

    if (denominator > 1.0f) {
        delta = 2.0f * (right - left) / denominator;
        if (delta > 1.0f) {
            delta = 1.0f;
        } else if (delta < -1.0f) {
            delta = -1.0f;
        }
    }
    return ((float) bin + delta) * BIN_HZ;
}

/*
 * Goertzel on the already windowed, mean-removed FFT input buffer.  Windowed
 * data removes the leakage from neighbouring components, and normalising by the
 * measured window sum means no window-shape constant is hard coded.
 * Returns the component amplitude (peak, not peak-to-peak) in ADC counts.
 */
static float goertzel_amplitude_counts(float frequency, float normalizeScale)
{
    float omega = TWO_PI_F * frequency / (float) SIGNAL_SAMPLE_RATE_HZ;
    float cosine = cosf(omega);
    float sine = sinf(omega);
    float coefficient = 2.0f * cosine;
    float state1 = 0.0f;
    float state2 = 0.0f;
    uint32_t i;

    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        float state0 = (float) g_fftInput[i] + (coefficient * state1) - state2;
        state2 = state1;
        state1 = state0;
    }

    {
        float real = state1 - (state2 * cosine);
        float imag = state2 * sine;
        float magnitude = sqrtf((real * real) + (imag * imag));
        return (2.0f * magnitude / g_windowSum) * normalizeScale;
    }
}

/* Fill g_fftInput with the windowed, mean-removed, peak-normalised record.
 * arm_rfft_q15() destroys its input buffer, so this is called again before the
 * Goertzel pass. */
static void build_fft_input(int32_t maxAbs)
{
    uint32_t i;

    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        int32_t centered = (int32_t) g_adcSamples[i] - g_mean;
        int32_t normalized = (centered * FFT_INPUT_PEAK) / maxAbs;

        if (normalized > 32767L) {
            normalized = 32767L;
        } else if (normalized < -32767L) {
            normalized = -32767L;
        }
        g_fftInput[i] = (q15_t) ((normalized * (int32_t) g_window[i]) / 32767L);
    }
}

static void build_waveform(SignalMeasurement *result, int32_t maxAbs,
    float fundamental)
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

    /* Interpolate between samples instead of clamping the window length, so the
     * requested number of cycles is shown at any frequency in band. */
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
        int32_t value = (int32_t) g_adcSamples[i] - g_mean;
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
        int32_t first;
        int32_t second;
        float centered;
        int32_t display;

        if ((index + 1U) >= SIGNAL_SAMPLE_COUNT) {
            index = SIGNAL_SAMPLE_COUNT - 2U;
            fraction = 1.0f;
        }
        first = (int32_t) g_adcSamples[index] - g_mean;
        second = (int32_t) g_adcSamples[index + 1U] - g_mean;
        centered = (float) first + (((float) (second - first)) * fraction);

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
    float sum = 0.0f;

    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        float value = 0.5f * (1.0f - cosf((TWO_PI_F * (float) i) /
            (float) SIGNAL_SAMPLE_COUNT));
        g_window[i] = (q15_t) ((value * 32767.0f) + 0.5f);
        sum += (float) g_window[i] / 32767.0f;
    }
    g_windowSum = sum;

    SignalMeasurement_resetHistory();

    DL_DMA_setSrcAddr(DMA, SIGNAL_ADC0_DMA_CHAN_ID,
        (uint32_t) DL_ADC12_getFIFOAddress(SIGNAL_ADC0_INST));

    /* SysConfig assigns the ADC channel pin but SDK 2.08 does not emit its
     * analog IOMUX call for this configuration.  Without this the analog path
     * to the pad stays disconnected and the ADC digitises nothing. */
    DL_GPIO_initPeripheralAnalogFunction(GPIO_SIGNAL_ADC0_IOMUX_C0);

    DL_TimerG_setCaptureCompareCtl(SIGNAL_TRIGGER_TIMER_INST,
        DL_TIMER_CC_MODE_COMPARE,
        DL_TIMER_CC_ZCOND_NONE | DL_TIMER_CC_ACOND_TIMCLK |
            DL_TIMER_CC_LCOND_NONE | DL_TIMER_CC_CCOND_NOCAPTURE,
        DL_TIMER_CC_0_INDEX);
    DL_TimerG_setCaptureCompareValue(SIGNAL_TRIGGER_TIMER_INST,
        SIGNAL_TRIGGER_CC0_TICKS, DL_TIMER_CC_0_INDEX);

    return arm_rfft_init_8192_q15(&g_rfft, 0U, 1U) == ARM_MATH_SUCCESS;
}

void SignalMeasurement_resetHistory(void)
{
    g_historyCount = 0U;
}

bool SignalMeasurement_capture(void)
{
    uint32_t timeout = CAPTURE_TIMEOUT_LOOPS;

    DL_TimerG_stopCounter(SIGNAL_TRIGGER_TIMER_INST);
    DL_ADC12_disableConversions(SIGNAL_ADC0_INST);
    DL_DMA_disableChannel(DMA, SIGNAL_ADC0_DMA_CHAN_ID);
    DL_TimerG_setTimerCount(SIGNAL_TRIGGER_TIMER_INST, 0U);

    /* The FIFO packs two 12-bit results into each 32-bit DMA transfer. */
    DL_DMA_setDestAddr(DMA, SIGNAL_ADC0_DMA_CHAN_ID, (uint32_t) g_adcSamples);
    DL_DMA_setTransferSize(DMA, SIGNAL_ADC0_DMA_CHAN_ID,
        SIGNAL_SAMPLE_COUNT / 2U);
    DL_ADC12_clearDMATriggerStatus(SIGNAL_ADC0_INST,
        DL_ADC12_DMA_MEM1_RESULT_LOADED);
    DL_DMA_enableChannel(DMA, SIGNAL_ADC0_DMA_CHAN_ID);
    DL_ADC12_enableDMA(SIGNAL_ADC0_INST);
    DL_ADC12_enableConversions(SIGNAL_ADC0_INST);

    DL_TimerG_startCounter(SIGNAL_TRIGGER_TIMER_INST);

    while ((DL_DMA_getTransferSize(DMA, SIGNAL_ADC0_DMA_CHAN_ID) != 0U) &&
        (timeout > 0U)) {
        --timeout;
        __NOP();
    }

    DL_TimerG_stopCounter(SIGNAL_TRIGGER_TIMER_INST);
    DL_ADC12_disableConversions(SIGNAL_ADC0_INST);
    g_dmaRemaining = (uint16_t) (2U *
        DL_DMA_getTransferSize(DMA, SIGNAL_ADC0_DMA_CHAN_ID));
    return g_dmaRemaining == 0U;
}

void SignalMeasurement_getDmaRemaining(uint16_t *adc0, uint16_t *adc1)
{
    if (adc0 != NULL) {
        *adc0 = g_dmaRemaining;
    }
    if (adc1 != NULL) {
        *adc1 = 0U;
    }
}

void SignalMeasurement_getRawMeans(uint16_t *adc0, uint16_t *adc1)
{
    uint32_t sum = 0U;
    uint32_t i;
    const uint32_t count = 256U;

    for (i = 0U; i < count; ++i) {
        sum += (uint32_t) (g_adcSamples[i] & 0x0FFFU);
    }
    if (adc0 != NULL) {
        *adc0 = (uint16_t) (sum / count);
    }
    if (adc1 != NULL) {
        *adc1 = (uint16_t) (sum / count);
    }
}

bool SignalMeasurement_analyze(SignalMeasurement *result)
{
    uint64_t sum = 0U;
    uint64_t sumSquares = 0U;
    int32_t lowCode = 0;
    int32_t highCode = (int32_t) (ADC_CODE_COUNT - 1U);
    int32_t maxAbs;
    uint32_t maxBin = FFT_FIRST_BIN;
    uint32_t maxPower = 0U;
    uint32_t fundamentalBin;
    float fundamental;
    float normalizeScale;
    float componentAmplitude[SIGNAL_MAX_HARMONIC_ORDER];
    float mvPerCount = SIGNAL_ADC_REFERENCE_MV /
        (ADC_FULL_SCALE_COUNTS * SIGNAL_FRONTEND_GAIN);
    uint32_t stored = 0U;
    uint32_t accumulated;
    uint32_t order;
    uint32_t i;

    if (result == NULL) {
        return false;
    }

    memset(g_histogram, 0, sizeof(g_histogram));
    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        uint16_t sample = g_adcSamples[i] & 0x0FFFU;
        g_adcSamples[i] = sample;
        sum += sample;
        ++g_histogram[sample];
    }
    g_mean = (int32_t) ((sum + (SIGNAL_SAMPLE_COUNT / 2U)) /
        SIGNAL_SAMPLE_COUNT);

    for (i = 0U; i < SIGNAL_SAMPLE_COUNT; ++i) {
        int32_t centered = (int32_t) g_adcSamples[i] - g_mean;
        sumSquares += (uint64_t) ((int64_t) centered * centered);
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

    maxAbs = ((g_mean - lowCode) > (highCode - g_mean)) ? (g_mean - lowCode) :
        (highCode - g_mean);
    if (maxAbs <= 0) {
        return false;
    }
    normalizeScale = (float) maxAbs / (float) FFT_INPUT_PEAK;

    build_fft_input(maxAbs);
    arm_rfft_q15(&g_rfft, g_fftInput, g_fftOutput);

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

    /* The strongest component is not necessarily the fundamental.  Requiring
     * 25 % of the peak amplitude (about 6 % of the power) keeps noise from
     * dragging the reading down to f/2 or f/3. */
    fundamentalBin = maxBin;
    for (order = 2U; order <= 4U; ++order) {
        uint32_t candidate = (maxBin + (order / 2U)) / order;
        uint32_t centre;

        if (candidate <= FFT_FIRST_BIN) {
            break;
        }
        centre = candidate;
        if (bin_power(candidate + 1U) > bin_power(centre)) {
            centre = candidate + 1U;
        }
        if (bin_power(candidate - 1U) > bin_power(centre)) {
            centre = candidate - 1U;
        }
        if (bin_power(centre) >= (maxPower / 16U)) {
            fundamentalBin = centre;
            break;
        }
    }
    fundamental = refine_frequency(fundamentalBin);

    /* arm_rfft_q15() used g_fftInput as scratch, so rebuild it for Goertzel. */
    build_fft_input(maxAbs);

    for (order = 0U; order < SIGNAL_MAX_HARMONIC_ORDER; ++order) {
        componentAmplitude[order] = 0.0f;
    }

    /* A cheap FFT-bin check decides which orders are present; the accurate
     * Goertzel only runs on those. */
    for (order = 1U; order <= SIGNAL_MAX_HARMONIC_ORDER; ++order) {
        float frequency = fundamental * (float) order;
        uint32_t bin;
        uint32_t peakBin;

        if (frequency > (float) SIGNAL_BAND_MAX_HZ) {
            break;
        }
        bin = (uint32_t) ((frequency / BIN_HZ) + 0.5f);
        if ((bin <= FFT_FIRST_BIN) || (bin >= FFT_LAST_BIN)) {
            continue;
        }
        peakBin = bin;
        if (bin_power(bin + 1U) > bin_power(peakBin)) {
            peakBin = bin + 1U;
        }
        if (bin_power(bin - 1U) > bin_power(peakBin)) {
            peakBin = bin - 1U;
        }
        if (bin_power(peakBin) < (maxPower / 4096U)) {
            continue;
        }
        componentAmplitude[order - 1U] =
            goertzel_amplitude_counts(frequency, normalizeScale);
    }

    {
        float rmsCounts = sqrtf((float) sumSquares /
            (float) SIGNAL_SAMPLE_COUNT);
        uint32_t vppRaw = calibrate_x10(
            (float) (highCode - lowCode) * mvPerCount * 10.0f,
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
            result->harmonic_hz[stored] =
                (uint32_t) ((fundamental * (float) order) + 0.5f);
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

    build_waveform(result, maxAbs, fundamental);
    build_spectrum(result);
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
    return g_adcSamples;
}

const uint16_t *SignalMeasurement_samples1(void)
{
    return g_adcSamples;
}
