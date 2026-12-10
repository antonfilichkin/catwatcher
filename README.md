# catwatcher
A fun ESP32-based crawler robot built to roam around the house and help find the cat.

The rover hosts its own control panel: live camera picture, a drive pad, motor setup and firmware updates over Wi-Fi.

## Hardware

| Part | Notes |
|---|---|
| ESP32-CAM (AI-Thinker pinout) with OV2640 camera | Flashed over USB through the CH340 programmer board (ESP32-CAM-MB) |
| PCF8575 16-bit I2C expander | Drives the motor board from P00..P07 |
| L9110S 4-channel motor driver | One channel per omniwheel |
| 4 × DC motor with omniwheel | |
| Power converter | Feeds the motors and the 5 V logic |

## Wiring

```
ESP32-CAM          PCF8575              L9110S
---------          -------              ------
3V3  ──────────── VCC                   VCC ── motor supply (from the converter)
GND  ──────────── GND ───────────────── GND ── converter GND (one common ground)
GPIOa (SDA) ───── SDA
GPIOb (SCL) ───── SCL
                   P00 ──────────────── channel 1 IA (A-IA)
                   P01 ──────────────── channel 1 IB (A-IB)
                   P02 ──────────────── channel 2 IA
                   P03 ──────────────── channel 2 IB
                   P04 ──────────────── channel 3 IA
                   P05 ──────────────── channel 3 IB
                   P06 ──────────────── channel 4 IA
                   P07 ──────────────── channel 4 IB
```

- Power the PCF8575 from **3.3 V**: the ESP32 pins are not 5 V tolerant, and the module's pull-ups go to its VCC.
- SDA and SCL can be on any two of the free ESP32-CAM pins: **GPIO 2, 4, 12, 13, 14, 15**. The firmware finds them by itself at first boot. GPIO 4 also lights the flash LED, and GPIO 12 must not be pulled high at boot.
- The camera uses GPIO 0, 5, 18, 19, 21, 22, 23, 25, 26, 27, 32, 34, 35, 36 and 39; GPIO 16 is the PSRAM. Leave those alone.
- All motor grounds, the converter and the ESP32 must share one ground.
- L9110S logic: IA high + IB low = forward, IA low + IB high = reverse, both high = stop. The PCF8575 starts with every pin high, so the wheels stay still at power-on.

## Build

Needs ESP-IDF 6.1.

```powershell
. $env:IDF_PATH\export.ps1
Copy-Item src\secrets.h.example src\secrets.h   # then put your Wi-Fi name and password in it
idf.py set-target esp32                       # once
idf.py build
```

## First flash (USB)

```powershell
idf.py -p COM6 flash monitor
```

If it stops at `Connecting....` or says *Wrong boot mode*, put the ESP32 into download mode by hand: hold **IO0** on the programmer board, press and release **RST**, release **IO0**, and run the command again. Press **RST** after flashing to start the firmware.

The serial log then shows the panel address:

```
control panel: http://192.168.x.x/  or  http://catwatcher.local/
```

## Updates over Wi-Fi

Build, then either open the panel → **Firmware** → choose `build/catwatcher.bin` → **Update**, or:

```powershell
curl.exe --data-binary "@build/catwatcher.bin" http://catwatcher.local/api/ota
```

A new image runs on trial: if it does not reach Wi-Fi within 90 seconds, or crashes before that, the rover goes back to the previous firmware.

## Motor setup

Open the panel → **Motor setup**:

1. Check that the expander is found (green *motors* dot). If not, **Scan pins** and **use** the bus that has the PCF8575 (0x20–0x27).
2. Lift the rover so the wheels are off the ground. Hold **forward** on each channel and note which wheel turns and which way.
3. Pick the wheel layout, give each wheel its channel, tick **turns backwards** where needed, and **Save settings**.

Settings are kept in flash and survive updates.

## API

| Method | Path | |
|---|---|---|
| GET | `/` | control panel |
| GET | `/api/status` | firmware, Wi-Fi, camera and motor state (JSON) |
| GET | `:81/stream` | MJPEG video |
| GET | `/api/snapshot` | one JPEG |
| POST | `/api/drive?x=&y=&r=` | each −1, 0 or 1 (x right, y forward, r counter-clockwise); lasts 600 ms, repeat to keep moving |
| POST | `/api/stop` | stop all motors |
| POST | `/api/motor?ch=0..3&dir=` | run one motor channel (setup) |
| GET | `/api/scan` | look for I2C devices on the free pins |
| POST | `/api/config?sda=&scl=&addr=&layout=&p0..p3=&i0..i3=` | save motor settings |
| POST | `/api/ota` | body: `catwatcher.bin` |
| POST | `/api/reboot` | |
