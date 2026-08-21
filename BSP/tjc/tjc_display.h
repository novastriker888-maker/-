#ifndef TJC_DISPLAY_H
#define TJC_DISPLAY_H

#include "signal_measurement.h"

/* Match these names/IDs to the components in the HMI project. */
#define TJC_TEXT_VPP       "t_vpp"
#define TJC_TEXT_RMS       "t_rms"
#define TJC_TEXT_FREQUENCY "t_freq"
#define TJC_TEXT_H1        "t_h1"
#define TJC_TEXT_H2        "t_h2"
#define TJC_TEXT_H3        "t_h3"
#define TJC_WAVEFORM_ID    (1U)
#define TJC_SPECTRUM_ID    (2U)

void TJC_Display_init(void);
void TJC_Display_update(const SignalMeasurement *measurement);
void TJC_Display_updateWaveform(const SignalMeasurement *measurement);
void TJC_Display_showError(const char *message);
bool TJC_Display_takeCycleRequest(uint8_t *cycles);

#endif
