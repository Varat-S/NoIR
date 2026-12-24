#include <Arduino.h>
#include <LovyanGFX.hpp>
#include "esp_camera.h"
#include "img_converters.h"
#include "FS.h"
#include "SD_MMC.h"
#include <cstring>

#define SD_MMC_CLK   39
#define SD_MMC_CMD   38
#define SD_MMC_D0    40
#define SHUTTER_BTN  19  // dedicated capture button - wire to GND
#define PREVIEW_BTN  0   // BOOT button - show last captured frame
#define DEBOUNCE_MS  500

// Thumbnail dimensions after 1/8 decode of QXGA (2048x1536 -> 256x192)
#define THUMB_W 256
#define THUMB_H 192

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
        pcfg.pin_rst       = -1;   // RST tied to 3.3V, no GPIO needed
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

static int  captureIndex  = 0;
static bool previewActive = false;

// Static framebuffer in internal RAM — avoids PSRAM latency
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
    s->set_quality(s, 10);
    s->set_brightness(s, 0);
    s->set_contrast(s, 0);
    s->set_saturation(s, 0);
    s->set_sharpness(s, 0);
    s->set_raw_gma(s, 1);
    s->set_lenc(s, 1);
    s->set_whitebal(s, 1);
    s->set_wb_mode(s, 0);   // auto AWB for live view (framing only)
    s->set_aec2(s, 0);
    s->set_vflip(s, 1);
    delay(300);

    // Discard first 15 frames — AWB/AEC needs time to settle on live view
    for (int i = 0; i < 15; i++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) esp_camera_fb_return(fb);
    }

    Serial.println("Camera OK");

    pinMode(SHUTTER_BTN, INPUT_PULLUP);
    pinMode(PREVIEW_BTN, INPUT_PULLUP);

    SD_MMC.setPins(SD_MMC_CLK, SD_MMC_CMD, SD_MMC_D0);
    if (!SD_MMC.begin("/sdcard", true)) {  // true = 1-bit mode
        Serial.println("SD_MMC mount failed");
        return;
    }
    Serial.println("SD_MMC OK");

    // Scan for highest existing img_NNNN.jpg so counter survives reboots
    File root = SD_MMC.open("/");
    int maxIdx = -1;
    while (true) {
        File entry = root.openNextFile();
        if (!entry) break;
        int idx;
        if (sscanf(entry.name(), "img_%d.jpg", &idx) == 1 && idx > maxIdx)
            maxIdx = idx;
        entry.close();
    }
    root.close();
    captureIndex = maxIdx + 1;
    Serial.printf("Capture index starts at %d\n", captureIndex);
}

void captureFullRes() {
    esp_camera_deinit();

    camera_config_t still_cfg = camera_cfg;
    still_cfg.pixel_format = PIXFORMAT_JPEG;
    still_cfg.frame_size   = FRAMESIZE_QXGA;
    still_cfg.jpeg_quality = 4;   // near-lossless for editing
    still_cfg.fb_count     = 1;

    esp_err_t err = esp_camera_init(&still_cfg);
    if (err != ESP_OK) {
        Serial.printf("Still-mode camera init failed: 0x%x\n", err);
    } else {
        sensor_t *ss = esp_camera_sensor_get();
        ss->set_brightness(ss, 0);
        ss->set_contrast(ss, 0);
        ss->set_saturation(ss, 0);
        ss->set_sharpness(ss, 0);
        ss->set_raw_gma(ss, 1);
        ss->set_lenc(ss, 1);
        ss->set_whitebal(ss, 1);
        ss->set_wb_mode(ss, 4);       // home/tungsten — most aggressive red cut; sunny was wrong direction for Ye+no-IR-cut rig
        ss->set_aec2(ss, 0);
        ss->set_exposure_ctrl(ss, 1); // auto AEC — LUT is a colour transform, not exposure-dependent
        ss->set_gain_ctrl(ss, 1);     // auto AGC
        ss->set_vflip(ss, 1);
        // 2 frames for sensor register pipeline delay (AEC is locked so no settling needed)
        for (int i = 0; i < 2; i++) {
            camera_fb_t *wf = esp_camera_fb_get();
            if (wf) esp_camera_fb_return(wf);
        }
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) {
            char path[32];
            snprintf(path, sizeof(path), "/img_%04d.jpg", captureIndex);
            File f = SD_MMC.open(path, FILE_WRITE);
            if (f) {
                f.write(fb->buf, fb->len);
                f.close();
                Serial.printf("Saved %s (%u bytes)\n", path, fb->len);
            } else {
                Serial.println("Failed to open JPEG for write");
            }

            // Generate thumbnail from the same frame while fb is still live.
            // jpg2rgb565 at 1/8 scale: QXGA 2048x1536 -> THUMB_W x THUMB_H
            uint8_t *small_rgb = (uint8_t *)ps_malloc(THUMB_W * THUMB_H * 2);
            if (small_rgb) {
                if (jpg2rgb565(fb->buf, fb->len, small_rgb, JPG_SCALE_8X)) {
                    camera_fb_t thumb_fb = {};
                    thumb_fb.buf    = small_rgb;
                    thumb_fb.len    = THUMB_W * THUMB_H * 2;
                    thumb_fb.width  = THUMB_W;
                    thumb_fb.height = THUMB_H;
                    thumb_fb.format = PIXFORMAT_RGB565;
                    uint8_t *jpg_buf = nullptr;
                    size_t   jpg_len = 0;
                    if (frame2jpg(&thumb_fb, 12, &jpg_buf, &jpg_len)) {
                        char ppath[32];
                        snprintf(ppath, sizeof(ppath), "/img_%04dp.jpg", captureIndex);
                        File pf = SD_MMC.open(ppath, FILE_WRITE);
                        if (pf) {
                            pf.write(jpg_buf, jpg_len);
                            pf.close();
                            Serial.printf("Saved %s (%u bytes)\n", ppath, jpg_len);
                        }
                        free(jpg_buf);
                    }
                }
                free(small_rgb);
            }

            captureIndex++;
            esp_camera_fb_return(fb);
        } else {
            Serial.println("Still capture failed");
        }
    }

    esp_camera_deinit();
    esp_camera_init(&camera_cfg);

    sensor_t *s = esp_camera_sensor_get();
    s->set_framesize(s, FRAMESIZE_QQVGA);
    s->set_quality(s, 10);
    s->set_brightness(s, 0);
    s->set_contrast(s, 0);
    s->set_saturation(s, 0);
    s->set_sharpness(s, 0);
    s->set_raw_gma(s, 1);
    s->set_lenc(s, 1);
    s->set_whitebal(s, 1);
    s->set_wb_mode(s, 0);   // auto AWB for live view
    s->set_aec2(s, 0);
    s->set_vflip(s, 1);
}

// Loads the thumbnail for captureIndex-1 and pushes it to the display.
// Camera stays running — preview entry/exit has no reinit cost.
static void showPreview() {
    if (captureIndex == 0) return;

    char path[32];
    snprintf(path, sizeof(path), "/img_%04dp.jpg", captureIndex - 1);

    File f = SD_MMC.open(path);
    if (!f) { Serial.println("No preview file"); return; }

    size_t fileSize = f.size();
    uint8_t *jpg_buf = (uint8_t *)ps_malloc(fileSize);
    if (!jpg_buf) { f.close(); return; }
    f.read(jpg_buf, fileSize);
    f.close();

    uint8_t *rgb_buf = (uint8_t *)ps_malloc(THUMB_W * THUMB_H * 2);
    if (!rgb_buf) { free(jpg_buf); return; }

    if (jpg2rgb565(jpg_buf, fileSize, rgb_buf, JPG_SCALE_NONE)) {
        // jpg2rgb565 outputs standard little-endian RGB565; bswap each pixel so
        // LovyanGFX rgb_order=true (which expects LCD-CAM byte order) cancels it out
        uint16_t *px = (uint16_t *)rgb_buf;
        for (size_t i = 0; i < THUMB_W * THUMB_H; i++)
            px[i] = __builtin_bswap16(px[i]);
        display.fillScreen(TFT_BLACK);
        display.pushImage((320 - THUMB_W) / 2, (240 - THUMB_H) / 2,
                          THUMB_W, THUMB_H, (uint16_t *)rgb_buf);
    }

    free(jpg_buf);
    free(rgb_buf);
}

#define CHUNK_SRC_ROWS 10  // source rows processed per chunk
#define AEROCHROME_FX 0    // set to 1 to enable fake-IR channel swap (needs correct base colors first)

// Holds one chunk of upscaled output rows (2x in each dimension)
static uint16_t scaledBuf[320 * (CHUNK_SRC_ROWS * 2)];

// Swaps R and G (keeps B) to fake a color-IR look on ordinary visible light
static inline uint16_t aerochromeTransform(uint16_t px) {
    uint16_t r5 = (px >> 11) & 0x1F;
    uint16_t g6 = (px >> 5)  & 0x3F;
    uint16_t b5 = px & 0x1F;

    uint16_t r8 = (r5 * 255) / 31;
    uint16_t g8 = (g6 * 255) / 63;

    uint16_t newR5 = (g8 * 31) / 255;  // old green -> red
    uint16_t newG6 = (r8 * 63) / 255;  // old red -> green

    return (newR5 << 11) | (newG6 << 5) | b5;
}

void loop() {
    // Shutter (GPIO19) — always captures regardless of preview state
    static bool lastShutterState  = HIGH;
    static unsigned long lastShutterMs = 0;
    bool shutterState = digitalRead(SHUTTER_BTN);
    if (lastShutterState == HIGH && shutterState == LOW &&
        millis() - lastShutterMs > DEBOUNCE_MS) {
        previewActive = false;
        captureFullRes();
        lastShutterMs = millis();
    }
    lastShutterState = shutterState;

    // BOOT (GPIO0) — toggle preview of last captured frame
    static bool lastPreviewState  = HIGH;
    static unsigned long lastPreviewMs = 0;
    bool previewState = digitalRead(PREVIEW_BTN);
    if (lastPreviewState == HIGH && previewState == LOW &&
        millis() - lastPreviewMs > DEBOUNCE_MS) {
        if (!previewActive) {
            previewActive = true;
            showPreview();
        } else {
            previewActive = false;
            // live view overwrites the thumbnail naturally on the next frame push
        }
        lastPreviewMs = millis();
    }
    lastPreviewState = previewState;

    if (previewActive) return;

    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) return;

    memcpy(framebuf, fb->buf, fb->len);
    esp_camera_fb_return(fb);

#if AEROCHROME_FX
    size_t pixelCount = fb->len / 2;
    for (size_t i = 0; i < pixelCount; i++) {
        framebuf[i] = aerochromeTransform(framebuf[i]);
    }
#endif

    // Upscale 2x (nearest-neighbor) and push in chunks of CHUNK_SRC_ROWS source rows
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
        delayMicroseconds(100);  // brief pause between chunks
    }
}