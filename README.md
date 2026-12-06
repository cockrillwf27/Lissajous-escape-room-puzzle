# Phase Lock: Lissajous escape-room puzzle (EE-419 final project)

An IoT puzzle for the ECE escape room. Players turn two knobs that set the
frequency ratio and phase of an X-Y (Lissajous) oscilloscope display. When the
signal matches the target, the padlock opens on screen and the device reports
`solved` to AWS IoT over MQTT.

## Hardware

| Part | Notes |
|---|---|
| Adafruit ESP32-S3 Feather (4 MB flash, #5477) | target `esp32s3` |
| Adafruit 3.5" 480x320 TFT FeatherWing (HX8357D) | stacks on the Feather. SPI: MOSI 35, SCLK 36, CS 9, DC 10 |
| 2x Adafruit STEMMA QT rotary encoder (Seesaw) | daisy-chained. **0x36** = ratio, **0x37** = phase (A0 jumper closed) |

Two things that are easy to miss:
- **GPIO 7 powers the STEMMA QT port.** It must be driven high before any I2C traffic.
- **Read rotation from the encoder Delta register** (Seesaw base `0x11`, register `0x40`).
  Each Seesaw read is *write register address, wait ~500 us, then read*. The chip needs
  that gap to prepare the reply.

## Gameplay

1. **Title screen:** animated waveforms and "TURN A KNOB TO BEGIN".
2. **Puzzle:** starts at ratio **3:5** and phase **pi/2**. The knobs stop at the ends of
   their ranges (no wrap-around).
   - Ratios: 1:1, 1:2, 1:3, 2:3, 3:4, 3:5, 4:5, 5:6
   - Phases: 0, pi/4, pi/2, 3pi/4, pi
3. **Solved** at ratio **1:1** and phase **0**: the device publishes `solved`, the padlock
   unlocks, "ACCESS GRANTED" blinks, and after about 5 s it returns to the title screen.

Curves follow the standard Lissajous reference table (rows a:b, columns phase):
`x = -cos(b*t + phase/a)`, `y = -cos(a*t)`. The 3:5 row is drawn mirrored to match that table.

**Gated mode:** set `PUZZLE_REQUIRE_ENABLE 1` in `main/app_config.h`. The title screen then
shows **LOCKED * AWAITING SIGNAL** until the room controller sends `enable`, and the
puzzle locks again after each solve.

## MQTT interface (AWS IoT Core)

Device ID / client ID: `cockrillwf27-esp32s3`

| Topic | Direction | Payload |
|---|---|---|
| `ee419_lab/register` | device publishes on connect | `{"deviceId":"cockrillwf27-esp32s3","puzzle":"lissajous"}` |
| `ee419_lab/cockrillwf27-esp32s3/status` | device publishes on every change | `{"deviceId":..., "puzzle":"lissajous", "state":"locked\|idle\|active\|solved", "ratio":"3:5", "phase":"pi/2"}` |
| `ee419_lab/cockrillwf27-esp32s3/cmd` | device subscribes | `{"cmd":"reset"}`, `{"cmd":"enable"}`, `{"cmd":"disable"}`, `{"cmd":"solve"}` (a bare word also works) |
| `ee419_lab/unregister` | Last Will (sent by AWS if the device drops off) | `{"deviceId":"cockrillwf27-esp32s3"}` |

`state`: `locked` = waiting for `enable`; `idle` = title screen, ready to play;
`active` = puzzle in progress; `solved` = target matched. The last status is re-sent after
every reconnect, so a solve that happens while offline is still reported.

Commands: `reset` returns to the title screen. `enable` unlocks the title screen.
`disable` locks the puzzle and returns to the title screen. `solve` is an operator override
that plays the unlock sequence.

## Wi-Fi: one-time setup

On first boot (no saved network), the device creates an open Wi-Fi network named
**PhaseLock-Setup**. Join it from a phone or laptop; the setup page opens on its own,
or go to **http://192.168.4.1**. Enter the SSID (pre-filled with `NEB426`) and password.
The device saves them to flash and reboots.

To change networks, **hold either knob's push button while the board powers up** (about
3 s, until the screen says WI-FI RESET). The puzzle works offline; Wi-Fi and MQTT only add
reporting and remote control.

## Building

ESP-IDF v6.1, target `esp32s3`.

1. Put the AWS IoT credentials in `main/certs/`:
   - `AmazonRootCA1.pem`
   - `device.cert.pem` (the thing's certificate)
   - `device.private.key` (the thing's private key, **never commit this**)

   If any of the three is missing, the project still builds and runs, with MQTT disabled.
2. `idf.py build flash monitor`

   The first build downloads `espressif/mqtt` from the component registry, because
   ESP-IDF v6 no longer bundles it.

`sdkconfig.defaults` sets 4 MB flash, the "single factory app (large)" partition table
(Wi-Fi + TLS + MQTT do not fit the default 1 MB app partition), and a 240 MHz CPU.

## Source layout

| File | Purpose |
|---|---|
| `main/main.c` | boot sequence, Wi-Fi reset check, starts the `game` and `net` tasks |
| `main/game.c` | state machine, title / puzzle / unlock screens, Lissajous math |
| `main/gfx.c`, `font5x7.c` | 4-bit off-screen canvas, drawing, 5x7 font, region flush |
| `main/display.c` | HX8357D init and SPI pixel transfer (esp_lcd) |
| `main/encoders.c` | Seesaw encoders: delta reads, detent stepping with end stops, buttons |
| `main/wifi_portal.c`, `nvs_store.c` | Wi-Fi join and one-time captive-portal setup |
| `main/mqtt_app.c` | AWS IoT MQTT: register, status, commands, last will |
| `main/app_config.h` | device ID, endpoint, start/target values, gated mode |
| `tools/make_font.py` | regenerates `font5x7.c` from readable glyph art |
