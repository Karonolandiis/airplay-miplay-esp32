#pragma once

// From the original CAST 2.1.0 firmware. Validate electrically before use.
enum {
    KABU_I2S_BCLK = 8,
    KABU_I2S_WS = 17,
    KABU_I2S_DOUT = 18,
    KABU_I2S_MCLK = -1,
    KABU_I2S_DIN = -1,
    KABU_BUTTON = 6,
    KABU_RGB = 16,
    KABU_LED_COUNT = 2,
    KABU_SAMPLE_RATE_HZ = 48000
};
