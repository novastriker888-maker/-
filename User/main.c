/*------------------------------------------------------------------------------
 * 工程名： evm_test
 * 作者： 孔
 * 创建时间： 2025.12.26.18.25
 * 版本： V1.0
 * 描述： 该工程基于TI-M0SDK-2_08_00_03生成，推荐sysconfig-1.25.0配套使用；目前配置
 时钟树，使用外部40M晶振作为时钟源，时钟分支皆以最高频率运行，其主要为EVM测试代码。
 *----------------------------------------------------------------------------*/
#include "ti_msp_dl_config.h"
#include "bsp.h"

#include <stdio.h>

static SignalMeasurement g_measurement;

int main(void)
{
    SYSCFG_DL_init();

    TJC_Display_init();
    TJC_Display_showError("BOOT");
    delay_ms(500U);

    if (!SignalMeasurement_init()) {
        TJC_Display_showError("FFT INIT ERR");
        while (1) {
            __WFI();
        }
    }
    TJC_Display_showError("INIT OK");
    delay_ms(500U);

    while (1) {
        uint8_t requestedCycles;

        if (TJC_Display_takeCycleRequest(&requestedCycles)) {
            SignalMeasurement_setCycleCount(requestedCycles);
            /* The ADC frame is still valid.  Rebuild only the plot so a
             * 1/3-cycle button press does not wait for another full analysis. */
            if (SignalMeasurement_rebuildWaveform(&g_measurement)) {
                TJC_Display_updateWaveform(&g_measurement);
            }
        }
        if (!SignalMeasurement_capture()) {
            uint16_t remaining0;
            uint16_t remaining1;
            char message[40];

            SignalMeasurement_getDmaRemaining(&remaining0, &remaining1);
            (void) snprintf(message, sizeof(message), "TO %u/%u",
                (unsigned int) remaining0, (unsigned int) remaining1);
            TJC_Display_showError(message);
            continue;
        }
        if (!SignalMeasurement_analyze(&g_measurement)) {
            uint16_t mean0;
            uint16_t mean1;
            uint16_t min0;
            uint16_t max0;
            uint16_t min1;
            uint16_t max1;
            char message[40];

            SignalMeasurement_getRawMeans(&mean0, &mean1);
            SignalMeasurement_getRawRanges(&min0, &max0, &min1, &max1);
            if ((min0 < 16U) || (max0 > 4079U) ||
                (min1 < 16U) || (max1 > 4079U)) {
                (void) snprintf(message, sizeof(message), "CLIP %u-%u/%u-%u",
                    (unsigned int) min0, (unsigned int) max0,
                    (unsigned int) min1, (unsigned int) max1);
            } else {
                /* With a 1.65 V bias both means should be close to 2048. */
                (void) snprintf(message, sizeof(message), "NS %u/%u",
                    (unsigned int) mean0, (unsigned int) mean1);
            }
            TJC_Display_showError(message);
            continue;
        }
        TJC_Display_update(&g_measurement);
    }
}
