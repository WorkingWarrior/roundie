#pragma once

#include "driver/gpio.h"

/* Waveshare ESP32-S3-Touch-LCD-1.85B Rev1.1 wiring (docs/hardware-audit.md).
 * The only place in the firmware that names this board's GPIOs, buses and
 * I2C addresses. Do not reuse for the non-B 1.85: its wiring differs. */

/* Shared I2C master: touch, RTC, gauge and the audio codec. */
#define BOARD_I2C_PORT I2C_NUM_0
#define BOARD_I2C_SDA GPIO_NUM_11
#define BOARD_I2C_SCL GPIO_NUM_10
#define BOARD_I2C_DEVICE_HZ 100000

/* CST816S. Rev1.1: INT is driven low on touch; it is an RTC GPIO. */
#define BOARD_TOUCH_ADDRESS 0x15
#define BOARD_TOUCH_RESET GPIO_NUM_1
#define BOARD_TOUCH_INT GPIO_NUM_4

/* PCF85063 RTC and BQ27220 fuel gauge. */
#define BOARD_RTC_ADDRESS 0x51
#define BOARD_GAUGE_ADDRESS 0x55

/* BOOT: active low, pulled high, the ROM Download strap; input only. */
#define BOARD_BOOT_BUTTON GPIO_NUM_0

/* ST77916 on QSPI. No TE line is documented for the 1.85B. */
#define BOARD_LCD_SPI_HOST SPI2_HOST
#define BOARD_LCD_SCLK GPIO_NUM_40
#define BOARD_LCD_DATA0 GPIO_NUM_46
#define BOARD_LCD_DATA1 GPIO_NUM_45
#define BOARD_LCD_DATA2 GPIO_NUM_42
#define BOARD_LCD_DATA3 GPIO_NUM_41
#define BOARD_LCD_CS GPIO_NUM_21
#define BOARD_LCD_RESET GPIO_NUM_3

/* Backlight PWM. */
#define BOARD_BACKLIGHT GPIO_NUM_5
#define BOARD_BACKLIGHT_TIMER LEDC_TIMER_1
#define BOARD_BACKLIGHT_CHANNEL LEDC_CHANNEL_0

/* Speaker: ES8311 codec on the shared I2C bus, NS4150B amplifier enabled by
 * the codec driver through PA_CTRL. Microphones: ES7210 ADC on the same bus
 * and the same I2S port (full duplex: shared MCLK, BCLK and LRCK). Rev1.1
 * schematic (d4333dcc...9b6d): AD0 and AD1 to ground through R40/R41, so
 * 7-bit address 0x40; SDOUT1 through R50 to MIC_SD (GPIO39); MIC1 = U7 and
 * MIC2 = U11 (analog MEMS microphones); MIC3 = the speaker output through
 * 220 nF ("AEC", an echo reference); MIC4 not used. ES8311 ASDOUT is not
 * connected in the drawing. */
#define BOARD_CODEC_ADDRESS 0x18 /* 7-bit */
#define BOARD_I2S_PORT I2S_NUM_0
#define BOARD_I2S_MCLK GPIO_NUM_2
#define BOARD_I2S_BCLK GPIO_NUM_48
#define BOARD_I2S_WS GPIO_NUM_38
#define BOARD_I2S_DOUT GPIO_NUM_47
#define BOARD_I2S_DIN GPIO_NUM_39 /* MIC_SD, from the ES7210 */
#define BOARD_MIC_ADDRESS 0x40 /* 7-bit */
/* PGA gain of both microphones. esp_codec_dev 1.6.2 writes 30 dB in
 * es7210_open() but enables the inputs with its stored gain, 0 dB, on every
 * esp_codec_dev_open() (registers 0x43/0x44 read 0x10 during a capture);
 * esp_codec_dev_set_in_gain() makes it stick. */
#define BOARD_MIC_GAIN_DB 30
#define BOARD_SPEAKER_PA GPIO_NUM_9
