# Motors ON/OFF Switch Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A panel button that drives PCF8575 P10 (DRV8833 STBY): off at boot, refuses motion while off.

**Architecture:** `rover.c` keeps a `motors_on` flag and ORs bit 8 (P10) into every 16-bit port write. `web.c` adds `POST /api/motors?on=0|1`, maps "off" to HTTP 409, and reports the flag in `/api/status`. `panel.html` adds the header button and dims motion controls while off.

**Tech Stack:** ESP-IDF v6.1 C firmware (ESP32), plain HTML/JS panel embedded in the firmware.

**Spec:** `docs/superpowers/specs/2026-12-13-motor-enable-design.md`

## Global Constraints

- Enable pin is P10 = bit 8 of the 16-bit PCF8575 word (byte 2 of the I2C write, bit 0). Fixed in code.
- Off after every boot; switched off before OTA and reboot; never saved to NVS.
- Drive and motor-test while off: HTTP 409, body exactly `motors are off`.
- STOP and the 600 ms watchdog stop the wheels without changing on/off.
- No host test harness exists for this firmware: verification is `idf.py build` plus HTTP checks against the rover (192.168.1.21).

## Review Focus

- PCF not connected and the user presses ON: expect 503 "motor board (PCF8575) not connected", flag stays off.
- Switching OFF while a wheel is held: wheels stop and P10 goes low in the same write; the panel's hold loop then gets 409s, shows one toast, not a flood.
- PCF reconnect (config save or scan): `pcf_connect` must write the port with P10 reflecting the flag (off after boot), not leave it high.
- OTA start and reboot: motors switched off before flash writes begin.
- Two browser tabs: status polling (3 s) updates the button in the other tab.

---

### Task 1: Firmware enable flag and endpoint

**Files:**
- Modify: `src/rover.h`, `src/rover.c`, `src/web.c`

**Interfaces:**
- Produces: `esp_err_t rover_set_enabled(bool on);` (ESP_ERR_INVALID_STATE if no PCF; on false it stops wheels first), `bool rover_enabled(void);`. `rover_drive` and `rover_motor_test` return `ESP_ERR_NOT_ALLOWED` while off. `rover_status_json` gains `"enabled":true|false` at the top level of the rover object. `POST /api/motors?on=0|1` returns `ok`. `motor_result` maps `ESP_ERR_NOT_ALLOWED` to `409 Conflict` / `motors are off`.

- [ ] **Step 1:** In `write_channels`, clear bit 8 of `port` when `!motors_on` (start value 0xFFFF). Comment the L9110S line to describe the DRV8833 (both inputs high = brake).
- [ ] **Step 2:** `pcf_connect` success path: call `stop_locked()` so the first write after connect puts P10 low (flag is false at boot).
- [ ] **Step 3:** Add `rover_set_enabled` / `rover_enabled`; guard `rover_drive` and `rover_motor_test` with the flag (inside the lock).
- [ ] **Step 4:** `web.c`: add `motors_post` route (raise `max_uri_handlers` if the route count needs it; currently 16 with 12 used), the 409 mapping, and `rover_set_enabled(false)` in `reboot_post` and at OTA start next to `rover_stop()`.
- [ ] **Step 5:** Build: `idf.py build` (incremental, ~1–2 min). Expected: no warnings in the changed files.
- [ ] **Step 6:** Commit `src/rover.h src/rover.c src/web.c`.

### Task 2: Panel button

**Files:**
- Modify: `src/panel.html`

**Interfaces:**
- Consumes: `/api/motors?on=`, `status.rover.enabled`, 409 body `motors are off`.

- [ ] **Step 1:** Header: a button `id="motors-on"` after the motors status span, text `Motors: OFF` / `Motors: ON`, green when on. Click posts the opposite state, then `refresh()`.
- [ ] **Step 2:** In `render`, set the button from `s.rover.enabled`; toggle a `disabled-look` class (opacity .4) on `#pad` and `#motors` while off. Hide the button when `!r.pcf.ok`.
- [ ] **Step 3:** In `send()`, when a 409 arrives, stop the hold (`release(false)`) and toast once.
- [ ] **Step 4:** Build, OTA (~20 s upload + ~5 s restart), then verify on the rover:
  - `GET /api/status` → `"enabled":false` after boot.
  - `POST /api/motor?ch=0&dir=1` → 409 `motors are off`.
  - `POST /api/motors?on=1` → `ok`; motor test → 200 and the user sees the wheel turn.
  - `POST /api/motors?on=0` → wheels stop; STBY ~0 V.
- [ ] **Step 5:** Commit `src/panel.html`.
