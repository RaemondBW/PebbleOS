# LilyGO T5S3 4.7" e-paper PRO (lilygo_t5s3)

## Overview

:::{div} board-card

:Board: `lilygo_t5s3`
:SoC: Espressif ESP32-S3
:::

The LilyGO T5S3 4.7" e-paper PRO is an ESP32-S3 board (16 MiB flash, 8 MiB
octal PSRAM) with a 960 × 540 ED047TC1 e-paper panel, GT911 touch, a PCF8563
RTC, a BQ25896 charger and BQ27220 fuel gauge, an SD card, an SX1262 LoRa
radio and, on some versions, a GPS. The port is in bring-up: it builds, and
the panel driver's pixel mapping is checked on the host. It has not run on
the hardware yet.

The Pebble firmware runs as xteinkx4pro, with a larger screen than the X4 Pro:
268 × 480, drawn at twice its size, 536 × 960, which fills the panel mounted
in portrait (540 × 960) but for two columns at each side. The larger
framebuffers come out of the app's segment, which holds 34 KiB of code here
rather than 62 KiB; an app's heap is 512 KiB of the board's PSRAM instead. Native Xtensa apps built for xteinkx4pro run, laid out for the size
they are given. Store ARM apps (Aplite, Diorite, Flint) run through Samsa, at
their own size centred in a white frame: its tables and arenas are in PSRAM
after the app heap, which the ARM code reaches at 0x21000000, and its 8 KiB
host stack comes out of what the code leaves of the segment (in internal
SRAM, as flash writes run on it with the caches off). The BOOT button is Back, the capacitive Home
key below the display is Select, and Up and Down are touch gestures. The charger, backlight, sensors, vibration and microphone
are simulated.

## Display

The panel has no controller. The driver (`drivers/display/t5s3_epd.c`) scans
it from the SoC, with timing and power sequencing taken from
[EPD_Painter](https://github.com/tonywestonuk/EPD_Painter) (Apache-2.0):

- LCD_CAM's i8080 transmitter clocks each gate row's source data, two bits a
  pixel, out on the 8-bit bus by GDMA; GPIOs drive SPH, LE, SPV and CKV.
- The TPS65185 PMIC makes the drive voltages. Its enables and PWR_GOOD are on
  the PCA9555 expander's port 1. The panel is powered down once an update is
  done, or `power-off-idle-ms` (1.5 s) after the last one while the UI is in
  use: the PMIC's rails first, by a
  write that is retried until it lands, then its enables and wake line, and
  the row timing lines are left low.
- The driver keeps a 1-bit record of what the glass shows (64 KB of internal
  SRAM) and drives only pixels that change. A pass builds gate rows eight at a
  time from 8 × 8 transposed blocks of the framebuffer, so no full-panel drive
  buffer is needed, and PSRAM is not used.
- Every pass clocks every row, at a constant `pass-period-us` (10 ms), so each
  row gets the same dose however long its data took to build. Gate rows with
  nothing to drive are stepped past with a short gate pulse rather than held
  open with floats, as still pixels drift grey under a full scan. Building the
  rows runs from IRAM at `-O2` and the row timing lines are driven by register,
  which keeps a pass inside its period (8.8 to 10.3 ms measured; 3.7 ms of it
  is clocking the rows out).
- A touch or key press powers the panel up while the UI draws, so the first
  update after an idle spell does not wait the 42 ms the TPS65185 takes.
- Every drive is charge-balanced, as e-paper left with a net charge drifts
  grey once the drive stops. White to black is `drive-passes` (7) darkens.
  Black to white is an erase primed with `erase-prime` (2) darkens and then
  whitens for the drive plus twice the prime: each way the pixel gets the same
  net 7.
- An update within `interact-ms` (1.5 s) of a touch or key press, or within
  `settle-ms` of the last update, as an animation's frames are, is fast:
  `fast-passes` (7) darkens or whitens and no darkening first, so nothing
  flashes while scrolling. That is the same net charge as a full update, so
  the two mix without leaving any behind.
- A watchface's first frame takes every pixel to its opposite and back, both
  with full drives: one flash that cleans the screen it replaces and leaves no
  charge.
- The panel is driven only when the image changes, and powered down as soon
  as an update is done unless the UI is in use. `clean-passes` and
  `idle-refresh-s` can add a clean of what fast updates changed and a
  periodic one of the whole panel, but those charge it one way, and are off.
- Boot, and any change of the 180° rotation, starts with EPD_Painter's hard
  clear of the whole panel to white.

`drivers/display/t5s3_epd_scan.c` holds the pixel logic, free of hardware.

## Flashing

The board flashes over its USB port with the `esptool` runner, as the other
ESP32-S3 boards do. Before the first install, keep a copy of the factory
flash:

```shell
esptool --chip esp32s3 --port /dev/cu.usbmodemXXXX read-flash 0 0x1000000 t5s3-backup.bin
```

```shell
pbl configure --board lilygo_t5s3
pbl build
pbl run --resources --tty /dev/cu.usbmodemXXXX
pbl console --tty /dev/cu.usbmodemXXXX
```

If the board does not enter download mode by itself, hold BOOT, tap RESET and
release BOOT.

## Still to do

- The panel is mounted at 270°: upright with the Home key below it, as
  OpenTrailPaper shows it.
- Touch: the GT911's INT line did not wake the driver as a touch started, so
  the controller is also read every 20 ms (`poll-interval-ms`).
- Full-screen updates where most pixels change take longer than their pass
  period to build (a watchface's refresh, about 0.55 s).
- Buttons: the side button is on the PCA9555 (IO1.2) and needs a GPIO driver
  for the expander.
- BQ27220 fuel gauge and BQ25896 charger drivers, including ship mode for
  power off.
- Front light (PT4103 on GPIO11).
- Ghost cleaning: a deferred two-phase clean through white once interaction
  settles, as OpenTrailPaper does.
- PSRAM: the 8 MiB of octal PSRAM come up at early init, at 40 MHz DTR, and
  are mapped at 0x3c600000; app heaps use the first 512 KiB. The display's
  buffers stay in internal SRAM, which the scan reads every pass. Faster
  PSRAM (80 MHz, with timing tuning), and per-pixel drive state there.
- Grey: fills, spans and palettized images take a 4 × 4 ordered dither at
  the panel's resolution (`FRAMEBUFFER_SCALE2_FINE_DITHER`).
- Samsa: ARM apps whose code and stack leave less than 8 KiB of the 38 KiB
  segment do not start ("No room for the runtime's stack"); ARM workers do
  not have room for a host stack either.
