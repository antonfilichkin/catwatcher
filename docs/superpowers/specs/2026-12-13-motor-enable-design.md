# Motors ON/OFF switch (DRV8833 STBY on PCF8575 P10)

## Intent
The two DRV8833 boards sleep unless STBY is high. STBY on both boards is wired to PCF8575 P10. The user wants a panel
button that switches the motors on and off: a way to wake the drivers without a fixed 3.3 V wire, and a software master
switch so nothing moves unless it was switched on.

## Goals
- A "Motors: OFF / ON" button in the panel header, next to the motors status dot.
- While off, P10 is low, both drivers sleep, and drive and motor-test commands are refused with "motors are off".
  The panel shows that message and dims the drive pad and the motor-test buttons.
- Off after every boot, and switched off before an OTA update or a reboot. Not saved in NVS.
- STOP and the 600 ms watchdog keep stopping the wheels without switching the motors off.

## Non-goals
- Speed control / PWM.
- A configurable enable pin. P10 is fixed in code.

## Constraints
- The PCF8575 is quasi-bidirectional: a written 1 is a weak high (~100 µA). Tested on 2026-12-13: that holds STBY
  high on both boards.
- At power-on all PCF pins are high, so the drivers are briefly awake before the firmware runs. The motor inputs are high
  too, which is brake on the DRV8833, so nothing moves. The firmware writes P10 low as soon as it connects to the PCF.

## Approaches
1. **Enable bit kept in rover.c, written with every port write (chosen).** A single 16-bit write already sets the
   motor pins, so the enable bit is added to that write. A separate endpoint `/api/motors?on=0|1` switches it, and
   `/api/status` reports it.
2. Auto-enable on the first drive command and auto-disable after idle. Rejected: the user asked for an explicit button,
   and auto-enable defeats the master switch.
3. Leave P10 always high (the current behavior). Rejected: no software off.

## Builder's calls
- HTTP 409 for drive or motor-test while off, with the body "motors are off".
- When switched off, motors stop first, then P10 goes low in the same port write.
