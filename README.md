# NoIR

Firmware for a DIY ESP32-S3 digital camera built for **full-spectrum / infrared-style photography**. The camera sensor has its IR-cut filter removed ("NoIR"), so it records near-infrared light along with visible light. With a yellow filter on the lens, this setup is the usual starting point for imitating Kodak Aerochrome false-colour infrared film.

The camera has a live viewfinder on a 320×240 TFT, a shutter button that saves high-quality 2048×1536 JPEGs to a microSD card, and an on-device review of the last shot. A second, separate firmware turns the device into a focus-peaking tool for focusing the lens by hand.

---

## Features

- **Live viewfinder:** 160×120 RGB565 stream, enlarged 2× to fill a 320×240 ILI9341 display
- **Full-resolution stills:** QXGA (2048×1536) JPEG at quality 4 (near-lossless, good for editing)
- **Automatic thumbnails:** a 256×192 preview JPEG is saved next to every photo
- **Photo review:** the BOOT button shows the last captured photo on screen
- **File numbering survives reboots:** continues from the highest `img_NNNN.jpg` already on the card
- **IR-friendly white balance:** stills use the tungsten WB preset to reduce the red cast you get without an IR filter
- **Focus-assist firmware:** live sharpness score over a centre region, for setting focus by hand
- **Experimental Aerochrome-style preview:** an R/G channel swap for live view (off by default)

---

## Specifications

| | |
|---|---|
| MCU | ESP32-S3 (board target: `esp32-s3-devkitc-1`) |
| Memory | Octal PSRAM required (`qio_opi`), QIO flash |
| Framework | Arduino on PlatformIO (`espressif32` platform) |
| Camera sensor | DVP sensor supported by `esp32-camera` that can output **QXGA (2048×1536)**, e.g. OV3660 or OV5640, **with the IR-cut filter removed** |
| Live view | QQVGA 160×120, RGB565, 2 frame buffers in PSRAM, 20 MHz XCLK |
| Still capture | QXGA 2048×1536, JPEG quality 4, 1 frame buffer |
| Thumbnail | 256×192 JPEG (1/8-scale decode of the still), quality 12 |
| Display | ILI9341 320×240 SPI TFT, landscape, 27 MHz SPI write |
| Storage | microSD over SD_MMC, **1-bit mode** |
| Serial | 115200 baud |
| Libraries | `espressif/esp32-camera ^2.0.4`, `lovyan03/LovyanGFX ^1.1.16` |

> The pin map below matches common ESP32-S3 "CAM" dev boards (the ESP32-S3-EYE / Freenove-style camera pin layout). Those boards often ship with a 2 MP OV2640, which **cannot** do QXGA. Use a 3 MP+ sensor, or lower `FRAMESIZE_QXGA` in `captureFullRes()`.

---

## Wiring / pin map

### Camera (DVP)

| Signal | GPIO | | Signal | GPIO |
|---|---|---|---|---|
| XCLK | 15 | | D7 (Y9) | 16 |
| SIOD (SDA) | 4 | | D6 (Y8) | 17 |
| SIOC (SCL) | 5 | | D5 (Y7) | 18 |
| VSYNC | 6 | | D4 (Y6) | 12 |
| HREF | 7 | | D3 (Y5) | 10 |
| PCLK | 13 | | D2 (Y4) | 8 |
| PWDN | – | | D1 (Y3) | 9 |
| RESET | – | | D0 (Y2) | 11 |

### ILI9341 display (SPI2)

| Signal | GPIO |
|---|---|
| SCLK | 2 |
| MOSI | 1 |
| MISO | – (not used) |
| DC | 21 |
| CS | 14 |
| RST | tie to 3.3 V |
| VCC / LED | 3.3 V |

### microSD (SD_MMC, 1-bit)

| Signal | GPIO |
|---|---|
| CLK | 39 |
| CMD | 38 |
| D0 | 40 |

### Buttons

| Function | GPIO | Notes |
|---|---|---|
| Shutter | 19 | Momentary switch to GND (internal pull-up) |
| Preview | 0 | The board's BOOT button |

Both buttons ignore repeat presses for 500 ms (debounce).

---

## Optics

This firmware assumes a modified sensor:

1. **Remove the IR-cut filter** from the camera module (or buy a NoIR module).
2. **Optional: add a yellow filter** (e.g. Wratten #12 / Y2 equivalent) in front of the lens for an Aerochrome-style look. The yellow filter blocks blue light, which leaves room in the blue channel for IR after channel processing.
3. Removing the filter changes the focal plane, so **refocus the lens** with the focus tool (see below).

---

## Building and flashing

You need [PlatformIO](https://platformio.org/), either the CLI or the VS Code extension.

The project contains two firmware programs, chosen by PlatformIO environment:

| Environment | Source | Purpose |
|---|---|---|
| `esp32-s3-cam` | `src/main.cpp` | The camera |
| `esp32-s3-cam-focus` | `src/focus_main.cpp` | Focus-assist tool |

```bash
# Camera firmware
pio run -e esp32-s3-cam -t upload

# Focus tool
pio run -e esp32-s3-cam-focus -t upload

# Serial monitor
pio device monitor -b 115200
```

---

## Usage

### Camera (`esp32-s3-cam`)

1. Insert a FAT32-formatted microSD card and power on.
2. Frame the shot using the live view. Live view uses auto white balance and is only meant for framing, so its colours won't match the saved photo.
3. Press **Shutter (GPIO19)**. The camera:
   - switches to JPEG/QXGA mode with the tungsten WB preset, auto exposure and auto gain;
   - saves `/img_NNNN.jpg` (full resolution) and `/img_NNNNp.jpg` (256×192 thumbnail);
   - returns to live view.
   Live view pauses for a moment while the sensor reinitialises.
4. Press **BOOT (GPIO0)** to show the last photo's thumbnail. Press it again to go back to live view. Pressing the shutter while reviewing also exits the review and takes a new photo.

Serial output reports each step, e.g. `Saved /img_0007.jpg (812345 bytes)`.

### Focus tool (`esp32-s3-cam-focus`)

1. Flash the focus environment and point the camera at a detailed, high-contrast subject.
2. The screen shows live view, a **yellow box** marking the measurement area, and a score `F:nnnnnnn`.
3. Turn the lens slowly. **A higher score means sharper focus.** Stop at the peak.
4. Flash the camera firmware again.

The score is the sum of squared green-channel differences between neighbouring pixels in a 40×30 centre crop (80×60 on screen).

---

## SD card layout

```
/img_0000.jpg     full-resolution still (2048×1536)
/img_0000p.jpg    preview thumbnail (256×192)
/img_0001.jpg
/img_0001p.jpg
...
```

---

## Configuration

Compile-time switches in `src/main.cpp`:

| Define | Default | Effect |
|---|---|---|
| `AEROCHROME_FX` | `0` | `1` swaps the R and G channels in live view for a fake colour-IR look (preview only; saved JPEGs are unchanged) |
| `DEBOUNCE_MS` | `500` | Button debounce window |
| `CHUNK_SRC_ROWS` | `10` | Source rows sent to the display per SPI transfer |
| `SHUTTER_BTN` / `PREVIEW_BTN` | `19` / `0` | Button GPIOs |

Still-capture settings (resolution, JPEG quality, white-balance mode) are in `captureFullRes()`.

---

## Known limitations

- If the SD card fails to mount at boot, live view still runs but photos can't be saved. Check serial output for `SD_MMC mount failed`.
- Each photo fully reinitialises the camera driver (live → still → live), which adds a short pause.
- Live-view colours use auto WB and don't show the final IR colour rendering.
- `AEROCHROME_FX` is a visual experiment and needs a correctly balanced base image first.
- The capture counter only goes up. Deleting photos from the card won't reuse their numbers unless they were the highest ones.

---

## Project structure

```
NoIR/
├── platformio.ini        # shared settings + two build environments
├── src/
│   ├── main.cpp          # camera firmware
│   └── focus_main.cpp    # focus-assist firmware
└── .vscode/extensions.json
```
