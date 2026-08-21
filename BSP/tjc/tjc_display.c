#include "tjc_display.h"

#include <stdio.h>

#include "delay.h"
#include "ti_msp_dl_config.h"

/*
 * Waiting for the 0xFE handshake byte of the transparent-data command.  If the
 * screen TX line is not wired the wait simply times out and a fixed delay is
 * used instead, so the display still works with a TX-only connection.
 */
#define TJC_HANDSHAKE_TIMEOUT_US (100000U)

static uint8_t g_pendingCycleRequest;
static bool g_useTransparentTransfer = true;

/* HMI buttons send one ASCII byte: 0x31 for one cycle, 0x33 for three. */
static void handle_control_byte(uint8_t value)
{
    if (value == (uint8_t) '1') {
        g_pendingCycleRequest = 1U;
    } else if (value == (uint8_t) '3') {
        g_pendingCycleRequest = 3U;
    }
}

static void uart_write_byte(uint8_t value)
{
    DL_UART_Main_transmitDataBlocking(TJC_UART_INST, value);
}

static void send_terminator(void)
{
    uart_write_byte(0xFFU);
    uart_write_byte(0xFFU);
    uart_write_byte(0xFFU);
}

static void send_command(const char *command)
{
    while (*command != '\0') {
        uart_write_byte((uint8_t) *command++);
    }
    send_terminator();
}

static void flush_receive(void)
{
    uint8_t discarded;

    while (DL_UART_Main_receiveDataCheck(TJC_UART_INST, &discarded)) {
        /* Preserve button requests while dropping stale protocol replies. */
        handle_control_byte(discarded);
    }
}

static bool wait_for_byte(uint8_t expected, uint32_t timeoutUs)
{
    uint32_t elapsed = 0U;
    uint8_t received;

    while (elapsed < timeoutUs) {
        if (DL_UART_Main_receiveDataCheck(TJC_UART_INST, &received)) {
            if (received == expected) {
                return true;
            }
            handle_control_byte(received);
        }
        delay_us(10U);
        elapsed += 10U;
    }
    return false;
}

/*
 * Bulk waveform transfer.
 *
 * The previous version sent one "add id,ch,value" command per point.  For 400
 * waveform points plus 400 spectrum points that is roughly 11 kB of ASCII,
 * which takes about one second at 115200 baud and can overrun the screen's
 * receive buffer - dropped commands show up as a trace that is only partly
 * drawn.  The transparent-data command sends the same 400 points as 400 raw
 * bytes, roughly 25 times less traffic.
 */
static void send_wave_block(uint8_t componentId, const uint8_t *points,
    uint32_t count)
{
    char command[32];
    uint32_t i;

    if (!g_useTransparentTransfer) {
        for (i = 0U; i < count; ++i) {
            (void) snprintf(command, sizeof(command), "add %u,0,%u",
                (unsigned int) componentId, (unsigned int) points[i]);
            send_command(command);
        }
        return;
    }

    flush_receive();
    (void) snprintf(command, sizeof(command), "addt %u,0,%lu",
        (unsigned int) componentId, (unsigned long) count);
    send_command(command);

    if (!wait_for_byte(0xFEU, TJC_HANDSHAKE_TIMEOUT_US)) {
        /* The screen may already be waiting for exactly count raw bytes even
         * though its 0xFE reply was lost.  Drain that possible state with
         * harmless zeros before switching permanently to command mode. */
        for (i = 0U; i < count; ++i) {
            uart_write_byte(0U);
        }
        send_terminator();
        (void) wait_for_byte(0xFDU, TJC_HANDSHAKE_TIMEOUT_US);
        g_useTransparentTransfer = false;

        for (i = 0U; i < count; ++i) {
            (void) snprintf(command, sizeof(command), "add %u,0,%u",
                (unsigned int) componentId, (unsigned int) points[i]);
            send_command(command);
        }
        return;
    }

    for (i = 0U; i < count; ++i) {
        uart_write_byte(points[i]);
    }

    (void) wait_for_byte(0xFDU, TJC_HANDSHAKE_TIMEOUT_US);
}

static void set_text_x10(const char *component, uint32_t value,
    const char *unit)
{
    char command[64];

    (void) snprintf(command, sizeof(command), "%s.txt=\"%lu.%lu %s\"",
        component, (unsigned long) (value / 10U),
        (unsigned long) (value % 10U), unit);
    send_command(command);
}

static void set_component_text(const char *component, uint32_t frequency,
    uint32_t amplitude_x10, bool present)
{
    char command[80];

    if (present) {
        (void) snprintf(command, sizeof(command),
            "%s.txt=\"%lu.%luk %lumV\"", component,
            (unsigned long) (frequency / 1000U),
            (unsigned long) ((frequency % 1000U) / 100U),
            (unsigned long) ((amplitude_x10 + 5U) / 10U));
    } else {
        (void) snprintf(command, sizeof(command), "%s.txt=\"---\"", component);
    }
    send_command(command);
}

static void set_frequency(uint32_t frequency)
{
    char command[64];

    (void) snprintf(command, sizeof(command), "%s.txt=\"%lu Hz\"",
        TJC_TEXT_FREQUENCY, (unsigned long) frequency);
    send_command(command);
}

static void clear_wave(uint8_t componentId)
{
    char command[20];

    (void) snprintf(command, sizeof(command), "cle %u,255",
        (unsigned int) componentId);
    send_command(command);
}

void TJC_Display_init(void)
{
    g_pendingCycleRequest = 0U;
    g_useTransparentTransfer = true;

    /* The display boots more slowly than the MCU and drops early commands. */
    delay_ms(1200U);
    flush_receive();
    send_command("bkcmd=0");
}

bool TJC_Display_takeCycleRequest(uint8_t *cycles)
{
    uint8_t received;

    /* Pick up bytes that arrived after the last display transfer. */
    while (DL_UART_Main_receiveDataCheck(TJC_UART_INST, &received)) {
        handle_control_byte(received);
    }

    if ((cycles == NULL) || (g_pendingCycleRequest == 0U)) {
        return false;
    }
    *cycles = g_pendingCycleRequest;
    g_pendingCycleRequest = 0U;
    return true;
}

void TJC_Display_update(const SignalMeasurement *measurement)
{
    static const char *const componentNames[3] = {
        TJC_TEXT_H1, TJC_TEXT_H2, TJC_TEXT_H3
    };
    uint32_t i;

    set_text_x10(TJC_TEXT_VPP, measurement->vpp_mv_x10, "mV");
    set_text_x10(TJC_TEXT_RMS, measurement->rms_mv_x10, "mV");
    set_frequency(measurement->fundamental_hz);

    for (i = 0U; i < 3U; ++i) {
        set_component_text(componentNames[i], measurement->harmonic_hz[i],
            measurement->harmonic_mv_x10[i], measurement->harmonic_present[i]);
    }

    clear_wave(TJC_WAVEFORM_ID);
    send_wave_block(TJC_WAVEFORM_ID, measurement->waveform,
        SIGNAL_WAVE_POINT_COUNT);

    clear_wave(TJC_SPECTRUM_ID);
    send_wave_block(TJC_SPECTRUM_ID, measurement->spectrum,
        SIGNAL_SPECTRUM_POINT_COUNT);
}

void TJC_Display_updateWaveform(const SignalMeasurement *measurement)
{
    clear_wave(TJC_WAVEFORM_ID);
    send_wave_block(TJC_WAVEFORM_ID, measurement->waveform,
        SIGNAL_WAVE_POINT_COUNT);
}

void TJC_Display_showError(const char *message)
{
    char command[80];

    (void) snprintf(command, sizeof(command), "%s.txt=\"%s\"",
        TJC_TEXT_FREQUENCY, message);
    send_command(command);
}
