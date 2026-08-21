/*
 * Copyright (c) 2023, Texas Instruments Incorporated
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * *  Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *
 * *  Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * *  Neither the name of Texas Instruments Incorporated nor the names of
 *    its contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 * OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE,
 * EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 *  ============ ti_msp_dl_config.c =============
 *  Configured MSPM0 DriverLib module definitions
 *
 *  DO NOT EDIT - This file is generated for the MSPM0G351X
 *  by the SysConfig tool.
 */

#include "ti_msp_dl_config.h"

/*
 *  ======== SYSCFG_DL_init ========
 *  Perform any initialization needed before using any board APIs
 */
SYSCONFIG_WEAK void SYSCFG_DL_init(void)
{
    SYSCFG_DL_initPower();
    SYSCFG_DL_GPIO_init();
    /* Module-Specific Initializations*/
    SYSCFG_DL_SYSCTL_init();
    SYSCFG_DL_SIGNAL_TRIGGER_TIMER_init();
    SYSCFG_DL_TJC_UART_init();
    SYSCFG_DL_SIGNAL_ADC0_init();
    SYSCFG_DL_SIGNAL_ADC1_init();
    SYSCFG_DL_DMA_init();
}



SYSCONFIG_WEAK void SYSCFG_DL_initPower(void)
{
    DL_GPIO_reset(GPIOA);
    DL_GPIO_reset(GPIOB);
    DL_GPIO_reset(GPIOC);
    DL_TimerG_reset(SIGNAL_TRIGGER_TIMER_INST);
    DL_UART_Main_reset(TJC_UART_INST);
    DL_ADC12_reset(SIGNAL_ADC0_INST);
    DL_ADC12_reset(SIGNAL_ADC1_INST);


    DL_GPIO_enablePower(GPIOA);
    DL_GPIO_enablePower(GPIOB);
    DL_GPIO_enablePower(GPIOC);
    DL_TimerG_enablePower(SIGNAL_TRIGGER_TIMER_INST);
    DL_UART_Main_enablePower(TJC_UART_INST);
    DL_ADC12_enablePower(SIGNAL_ADC0_INST);
    DL_ADC12_enablePower(SIGNAL_ADC1_INST);

    delay_cycles(POWER_STARTUP_DELAY);
}

SYSCONFIG_WEAK void SYSCFG_DL_GPIO_init(void)
{

    DL_GPIO_initPeripheralAnalogFunction(GPIO_HFXIN_IOMUX);
    DL_GPIO_initPeripheralAnalogFunction(GPIO_HFXOUT_IOMUX);

    DL_GPIO_initPeripheralOutputFunction(
        GPIO_TJC_UART_IOMUX_TX, GPIO_TJC_UART_IOMUX_TX_FUNC);
    DL_GPIO_initPeripheralInputFunction(
        GPIO_TJC_UART_IOMUX_RX, GPIO_TJC_UART_IOMUX_RX_FUNC);

}


static const DL_SYSCTL_SYSPLLConfig gSYSPLLConfig = {
    .inputFreq              = DL_SYSCTL_SYSPLL_INPUT_FREQ_32_48_MHZ,
	.rDivClk2x              = 1,
	.rDivClk1               = 0,
	.rDivClk0               = 0,
	.enableCLK2x            = DL_SYSCTL_SYSPLL_CLK2X_DISABLE,
	.enableCLK1             = DL_SYSCTL_SYSPLL_CLK1_DISABLE,
	.enableCLK0             = DL_SYSCTL_SYSPLL_CLK0_ENABLE,
	.sysPLLMCLK             = DL_SYSCTL_SYSPLL_MCLK_CLK0,
	.sysPLLRef              = DL_SYSCTL_SYSPLL_REF_HFCLK,
	.qDiv                   = 3,
	.pDiv                   = DL_SYSCTL_SYSPLL_PDIV_1
};
SYSCONFIG_WEAK void SYSCFG_DL_SYSCTL_init(void)
{

	//Low Power Mode is configured to be SLEEP0
    DL_SYSCTL_setBORThreshold(DL_SYSCTL_BOR_THRESHOLD_LEVEL_0);
    DL_SYSCTL_setFlashWaitState(DL_SYSCTL_FLASH_WAIT_STATE_2);

    
	DL_SYSCTL_setSYSOSCFreq(DL_SYSCTL_SYSOSC_FREQ_BASE);
	/* Set default configuration */
	DL_SYSCTL_disableHFXT();
	DL_SYSCTL_disableSYSPLL();
    DL_SYSCTL_setHFCLKSourceHFXTParams(DL_SYSCTL_HFXT_RANGE_32_48_MHZ,10, false);
    DL_SYSCTL_configSYSPLL((DL_SYSCTL_SYSPLLConfig *) &gSYSPLLConfig);
    DL_SYSCTL_setULPCLKDivider(DL_SYSCTL_ULPCLK_DIV_2);
    DL_SYSCTL_setHFCLKDividerForMFPCLK(DL_SYSCTL_HFCLK_MFPCLK_DIVIDER_10);
    DL_SYSCTL_enableMFCLK();
    DL_SYSCTL_enableMFPCLK();
	DL_SYSCTL_setMFPCLKSource(DL_SYSCTL_MFPCLK_SOURCE_HFCLK);
    DL_SYSCTL_setMCLKSource(SYSOSC, HSCLK, DL_SYSCTL_HSCLK_SOURCE_SYSPLL);

}



/*
 * Timer clock configuration to be sourced by BUSCLK /  (40000000 Hz)
 * timerClkFreq = (timerClkSrc / (timerClkDivRatio * (timerClkPrescale + 1)))
 *   40000000 Hz = 40000000 Hz / (1 * (0 + 1))
 */
static const DL_TimerG_ClockConfig gSIGNAL_TRIGGER_TIMERClockConfig = {
    .clockSel    = DL_TIMER_CLOCK_BUSCLK,
    .divideRatio = DL_TIMER_CLOCK_DIVIDE_1,
    .prescale    = 0U,
};

/*
 * Timer load value (where the counter starts from) is calculated as (timerPeriod * timerClockFreq) - 1
 * SIGNAL_TRIGGER_TIMER_INST_LOAD_VALUE = (300 ns * 40000000 Hz) - 1
 */
static const DL_TimerG_TimerConfig gSIGNAL_TRIGGER_TIMERTimerConfig = {
    .period     = SIGNAL_TRIGGER_TIMER_INST_LOAD_VALUE,
    .timerMode  = DL_TIMER_TIMER_MODE_PERIODIC_UP,
    .startTimer = DL_TIMER_STOP,
};

SYSCONFIG_WEAK void SYSCFG_DL_SIGNAL_TRIGGER_TIMER_init(void) {

    DL_TimerG_setClockConfig(SIGNAL_TRIGGER_TIMER_INST,
        (DL_TimerG_ClockConfig *) &gSIGNAL_TRIGGER_TIMERClockConfig);

    DL_TimerG_initTimerMode(SIGNAL_TRIGGER_TIMER_INST,
        (DL_TimerG_TimerConfig *) &gSIGNAL_TRIGGER_TIMERTimerConfig);
    DL_TimerG_enableClock(SIGNAL_TRIGGER_TIMER_INST);


    DL_TimerG_enableEvent(SIGNAL_TRIGGER_TIMER_INST, DL_TIMERG_EVENT_ROUTE_1, (DL_TIMERG_EVENT_CC0_UP_EVENT));

    DL_TimerG_setPublisherChanID(SIGNAL_TRIGGER_TIMER_INST, DL_TIMERG_PUBLISHER_INDEX_0, SIGNAL_TRIGGER_TIMER_INST_PUB_0_CH);

    DL_TimerG_enableEvent(SIGNAL_TRIGGER_TIMER_INST, DL_TIMERG_EVENT_ROUTE_2, (DL_TIMERG_EVENT_CC1_UP_EVENT));

    DL_TimerG_setPublisherChanID(SIGNAL_TRIGGER_TIMER_INST, DL_TIMERG_PUBLISHER_INDEX_1, SIGNAL_TRIGGER_TIMER_INST_PUB_1_CH);


}


static const DL_UART_Main_ClockConfig gTJC_UARTClockConfig = {
    .clockSel    = DL_UART_MAIN_CLOCK_BUSCLK,
    .divideRatio = DL_UART_MAIN_CLOCK_DIVIDE_RATIO_1
};

static const DL_UART_Main_Config gTJC_UARTConfig = {
    .mode        = DL_UART_MAIN_MODE_NORMAL,
    .direction   = DL_UART_MAIN_DIRECTION_TX_RX,
    .flowControl = DL_UART_MAIN_FLOW_CONTROL_NONE,
    .parity      = DL_UART_MAIN_PARITY_NONE,
    .wordLength  = DL_UART_MAIN_WORD_LENGTH_8_BITS,
    .stopBits    = DL_UART_MAIN_STOP_BITS_ONE
};

SYSCONFIG_WEAK void SYSCFG_DL_TJC_UART_init(void)
{
    DL_UART_Main_setClockConfig(TJC_UART_INST, (DL_UART_Main_ClockConfig *) &gTJC_UARTClockConfig);

    DL_UART_Main_init(TJC_UART_INST, (DL_UART_Main_Config *) &gTJC_UARTConfig);
    /*
     * Configure baud rate by setting oversampling and baud rate divisors.
     *  Target baud rate: 115200
     *  Actual baud rate: 115190.78
     */
    DL_UART_Main_setOversampling(TJC_UART_INST, DL_UART_OVERSAMPLING_RATE_16X);
    DL_UART_Main_setBaudRateDivisor(TJC_UART_INST, TJC_UART_IBRD_80_MHZ_115200_BAUD, TJC_UART_FBRD_80_MHZ_115200_BAUD);


    /* Configure FIFOs */
    DL_UART_Main_enableFIFOs(TJC_UART_INST);
    DL_UART_Main_setRXFIFOThreshold(TJC_UART_INST, DL_UART_RX_FIFO_LEVEL_ONE_ENTRY);
    DL_UART_Main_setTXFIFOThreshold(TJC_UART_INST, DL_UART_TX_FIFO_LEVEL_EMPTY);

    DL_UART_Main_enable(TJC_UART_INST);
}

/* SIGNAL_ADC0 Initialization */
static const DL_ADC12_ClockConfig gSIGNAL_ADC0ClockConfig = {
    .clockSel       = DL_ADC12_CLOCK_ULPCLK,
    .divideRatio    = DL_ADC12_CLOCK_DIVIDE_1,
    .freqRange      = DL_ADC12_CLOCK_FREQ_RANGE_32_TO_40,
};
SYSCONFIG_WEAK void SYSCFG_DL_SIGNAL_ADC0_init(void)
{
    DL_ADC12_setClockConfig(SIGNAL_ADC0_INST, (DL_ADC12_ClockConfig *) &gSIGNAL_ADC0ClockConfig);
    DL_ADC12_initSingleSample(SIGNAL_ADC0_INST,
        DL_ADC12_REPEAT_MODE_ENABLED, DL_ADC12_SAMPLING_SOURCE_AUTO, DL_ADC12_TRIG_SRC_EVENT,
        DL_ADC12_SAMP_CONV_RES_12_BIT, DL_ADC12_SAMP_CONV_DATA_FORMAT_UNSIGNED);
    DL_ADC12_configConversionMem(SIGNAL_ADC0_INST, SIGNAL_ADC0_ADCMEM_0,
        DL_ADC12_INPUT_CHAN_0, DL_ADC12_REFERENCE_VOLTAGE_VDDA_VSSA, DL_ADC12_SAMPLE_TIMER_SOURCE_SCOMP0, DL_ADC12_AVERAGING_MODE_DISABLED,
        DL_ADC12_BURN_OUT_SOURCE_DISABLED, DL_ADC12_TRIGGER_MODE_TRIGGER_NEXT, DL_ADC12_WINDOWS_COMP_MODE_DISABLED);
    DL_ADC12_enableFIFO(SIGNAL_ADC0_INST);
    DL_ADC12_setPowerDownMode(SIGNAL_ADC0_INST,DL_ADC12_POWER_DOWN_MODE_MANUAL);
    DL_ADC12_setSampleTime0(SIGNAL_ADC0_INST,3);
    DL_ADC12_enableDMA(SIGNAL_ADC0_INST);
    DL_ADC12_setDMASamplesCnt(SIGNAL_ADC0_INST,1);
    DL_ADC12_enableDMATrigger(SIGNAL_ADC0_INST,(DL_ADC12_DMA_MEM1_RESULT_LOADED));
    DL_ADC12_setSubscriberChanID(SIGNAL_ADC0_INST,SIGNAL_ADC0_INST_SUB_CH);
    DL_ADC12_enableConversions(SIGNAL_ADC0_INST);
}
/* SIGNAL_ADC1 Initialization */
static const DL_ADC12_ClockConfig gSIGNAL_ADC1ClockConfig = {
    .clockSel       = DL_ADC12_CLOCK_ULPCLK,
    .divideRatio    = DL_ADC12_CLOCK_DIVIDE_1,
    .freqRange      = DL_ADC12_CLOCK_FREQ_RANGE_32_TO_40,
};
SYSCONFIG_WEAK void SYSCFG_DL_SIGNAL_ADC1_init(void)
{
    DL_ADC12_setClockConfig(SIGNAL_ADC1_INST, (DL_ADC12_ClockConfig *) &gSIGNAL_ADC1ClockConfig);
    DL_ADC12_initSingleSample(SIGNAL_ADC1_INST,
        DL_ADC12_REPEAT_MODE_ENABLED, DL_ADC12_SAMPLING_SOURCE_AUTO, DL_ADC12_TRIG_SRC_EVENT,
        DL_ADC12_SAMP_CONV_RES_12_BIT, DL_ADC12_SAMP_CONV_DATA_FORMAT_UNSIGNED);
    DL_ADC12_configConversionMem(SIGNAL_ADC1_INST, SIGNAL_ADC1_ADCMEM_0,
        DL_ADC12_INPUT_CHAN_8, DL_ADC12_REFERENCE_VOLTAGE_VDDA_VSSA, DL_ADC12_SAMPLE_TIMER_SOURCE_SCOMP0, DL_ADC12_AVERAGING_MODE_DISABLED,
        DL_ADC12_BURN_OUT_SOURCE_DISABLED, DL_ADC12_TRIGGER_MODE_TRIGGER_NEXT, DL_ADC12_WINDOWS_COMP_MODE_DISABLED);
    DL_ADC12_enableFIFO(SIGNAL_ADC1_INST);
    DL_ADC12_setPowerDownMode(SIGNAL_ADC1_INST,DL_ADC12_POWER_DOWN_MODE_MANUAL);
    DL_ADC12_setSampleTime0(SIGNAL_ADC1_INST,3);
    DL_ADC12_enableDMA(SIGNAL_ADC1_INST);
    DL_ADC12_setDMASamplesCnt(SIGNAL_ADC1_INST,1);
    DL_ADC12_enableDMATrigger(SIGNAL_ADC1_INST,(DL_ADC12_DMA_MEM1_RESULT_LOADED));
    DL_ADC12_setSubscriberChanID(SIGNAL_ADC1_INST,SIGNAL_ADC1_INST_SUB_CH);
    DL_ADC12_enableConversions(SIGNAL_ADC1_INST);
}

static const DL_DMA_Config gSIGNAL_ADC0_DMAConfig = {
    .transferMode   = DL_DMA_SINGLE_TRANSFER_MODE,
    .extendedMode   = DL_DMA_NORMAL_MODE,
    .destIncrement  = DL_DMA_ADDR_INCREMENT,
    .srcIncrement   = DL_DMA_ADDR_UNCHANGED,
    .destWidth      = DL_DMA_WIDTH_WORD,
    .srcWidth       = DL_DMA_WIDTH_WORD,
    .trigger        = SIGNAL_ADC0_INST_DMA_TRIGGER,
    .triggerType    = DL_DMA_TRIGGER_TYPE_EXTERNAL,
};

SYSCONFIG_WEAK void SYSCFG_DL_SIGNAL_ADC0_DMA_init(void)
{
    DL_DMA_initChannel(DMA, SIGNAL_ADC0_DMA_CHAN_ID , (DL_DMA_Config *) &gSIGNAL_ADC0_DMAConfig);
}
static const DL_DMA_Config gSIGNAL_ADC1_DMAConfig = {
    .transferMode   = DL_DMA_SINGLE_TRANSFER_MODE,
    .extendedMode   = DL_DMA_NORMAL_MODE,
    .destIncrement  = DL_DMA_ADDR_INCREMENT,
    .srcIncrement   = DL_DMA_ADDR_UNCHANGED,
    .destWidth      = DL_DMA_WIDTH_WORD,
    .srcWidth       = DL_DMA_WIDTH_WORD,
    .trigger        = SIGNAL_ADC1_INST_DMA_TRIGGER,
    .triggerType    = DL_DMA_TRIGGER_TYPE_EXTERNAL,
};

SYSCONFIG_WEAK void SYSCFG_DL_SIGNAL_ADC1_DMA_init(void)
{
    DL_DMA_initChannel(DMA, SIGNAL_ADC1_DMA_CHAN_ID , (DL_DMA_Config *) &gSIGNAL_ADC1_DMAConfig);
}
SYSCONFIG_WEAK void SYSCFG_DL_DMA_init(void){
    SYSCFG_DL_SIGNAL_ADC0_DMA_init();
    SYSCFG_DL_SIGNAL_ADC1_DMA_init();
}


