#include <Arduino.h>
#include <LovyanGFX.hpp>
#include "esp_camera.h"
#include <cstring>

class LGFX : public lgfx::LGFX_Device {
    lgfx::Panel_ILI9341 _panel_instance;
    lgfx::Bus_SPI       _bus_instance;

public:
    LGFX() {
        auto cfg = _bus_instance.config();
        cfg.spi_host    = SPI2_HOST;
        cfg.spi_mode    = 0;
        cfg.freq_write  = 27000000;
        cfg.freq_read   = 16000000;
        cfg.spi_3wire   = false;
        cfg.use_lock    = true;
        cfg.dma_channel = SPI_DMA_CH_AUTO;
        cfg.pin_sclk    = 2;
        cfg.pin_mosi    = 1;
        cfg.pin_miso    = -1;
        cfg.pin_dc      = 21;
        _bus_instance.config(cfg);
        _panel_instance.setBus(&_bus_instance);

        auto pcfg = _panel_instance.config();
        pcfg.pin_cs        = 14;
        pcfg.pin_rst       = -1;
        pcfg.pin_busy      = -1;
        pcfg.memory_width  = 240;
        pcfg.memory_height = 320;
        pcfg.panel_width   = 240;
        pcfg.panel_height  = 320;
        pcfg.offset_x      = 0;
        pcfg.offset_y      = 0;
        pcfg.readable      = false;
        pcfg.invert        = false;
        pcfg.rgb_order     = true;
        pcfg.dlen_16bit    = false;
        pcfg.bus_shared    = false;
        _panel_instance.config(pcfg);
        setPanel(&_panel_instance);
    }
};

LGFX display;

static uint16_t framebuf[160 * 120];

camera_config_t camera_cfg = {
    .pin_pwdn     = -1,
    .pin_reset    = -1,
    .pin_xclk     = 15,
    .pin_sscb_sda = 4,
    .pin_sscb_scl = 5,
    .pin_d7       = 16,
    .pin_d6       = 17,
    .pin_d5       = 18,
    .pin_d4       = 12,
    .pin_d3       = 10,
    .pin_d2       = 8,
    .pin_d1       = 9,
    .pin_d0       = 11,
    .pin_vsync    = 6,
    .pin_href     = 7,
    .pin_pclk     = 13,
    .xclk_freq_hz = 20000000,
    .ledc_timer   = LEDC_TIMER_0,
    .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = PIXFORMAT_RGB565,
    .frame_size   = FRAMESIZE_QQVGA,
    .jpeg_quality = 12,
    .fb_count     = 2,
    .fb_location  = CAMERA_FB_IN_PSRAM,
    .grab_mode    = CAMERA_GRAB_LATEST
};

// Centre crop for focus measurement (source coords, pre-upscale)
#define FOCUS_X  60
#define FOCUS_Y  45
#define FOCUS_W  40
#define FOCUS_H  30

// Sum of squared green-channel differences between adjacent pixels.
// Higher value = more high-frequency detail = sharper focus.
static uint32_t focusScore() {
    uint32_t score = 0;
    for (int y = FOCUS_Y; y < FOCUS_Y + FOCUS_H - 1; y++) {
        for (int x = FOCUS_X; x < FOCUS_X + FOCUS_W - 1; x++) {
            int g0 = (framebuf[y * 160 + x]           >> 5) & 0x3F;
            int gr = (framebuf[y * 160 + x + 1]       >> 5) & 0x3F;
            int gb = (framebuf[(y + 1) * 160 + x]     >> 5) & 0x3F;
            int dh = g0 - gr, dv = g0 - gb;
            score += (uint32_t)(dh * dh + dv * dv);
        }
    }
    return score;
}

#define CHUNK_SRC_ROWS 10
static uint16_t scaledBuf[320 * (CHUNK_SRC_ROWS * 2)];

void setup() {
    Serial.begin(115200);
    delay(500);

    pinMode(14, OUTPUT);
    digitalWrite(14, HIGH);

    display.init();
    display.setRotation(1);
    display.fillScreen(TFT_BLACK);
    Serial.println("Display OK");

    esp_err_t err = esp_camera_init(&camera_cfg);
    if (err != ESP_OK) {
        Serial.printf("Camera init failed: 0x%x\n", err);
        display.setTextColor(TFT_RED);
        display.setCursor(0, 0);
        display.println("Camera init failed!");
        while (true);
    }

    sensor_t *s = esp_camera_sensor_get();
    s->set_framesize(s, FRAMESIZE_QQVGA);
    s->set_brightness(s, 1);
    s->set_saturation(s, 0);
    s->set_vflip(s, 1);
    delay(300);

    for (int i = 0; i < 15; i++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) esp_camera_fb_return(fb);
    }
    Serial.println("Focus tool ready");
}

void loop() {
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) return;

    memcpy(framebuf, fb->buf, fb->len);
    esp_camera_fb_return(fb);

    uint32_t score = focusScore();

    // Push 2x upscaled frame
    for (int sy = 0; sy < 120; sy += CHUNK_SRC_ROWS) {
        for (int row = 0; row < CHUNK_SRC_ROWS; row++) {
            uint16_t *srcRow  = framebuf + (sy + row) * 160;
            uint16_t *dstRow0 = scaledBuf + (row * 2) * 320;
            uint16_t *dstRow1 = dstRow0 + 320;
            for (int x = 0; x < 160; x++) {
                uint16_t px = srcRow[x];
                dstRow0[x * 2]     = px;
                dstRow0[x * 2 + 1] = px;
            }
            memcpy(dstRow1, dstRow0, 320 * sizeof(uint16_t));
        }
        display.startWrite();
        display.pushImage(0, sy * 2, 320, CHUNK_SRC_ROWS * 2, scaledBuf);
        display.endWrite();
        digitalWrite(14, HIGH);
    }

    // Focus zone box (source crop mapped to 2x display coords)
    display.drawRect(FOCUS_X * 2, FOCUS_Y * 2, FOCUS_W * 2, FOCUS_H * 2, TFT_YELLOW);

    // Score readout — drawn last so it sits on top of the image
    display.setTextColor(TFT_YELLOW, TFT_BLACK);
    display.setTextSize(2);
    display.setCursor(4, 4);
    display.printf("F:%7lu", (unsigned long)score);
}
