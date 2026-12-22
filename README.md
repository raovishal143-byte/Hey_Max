# Hey Max — ESP32-S3 Hardware Diagnostic

Standalone diagnostic firmware for the Hey Max prototype. It repeatedly tests the three LEDs and sends two audible test tones to a MAX98357A I2S amplifier.

## Wiring

| Module | Signal | ESP32-S3 GPIO |
|---|---|---:|
| MAX98357A | BCLK / BCK | 3 |
| MAX98357A | LRC / WS | 4 |
| MAX98357A | DIN | 2 |
| LED 1 | GPIO | 8 |
| LED 2 | GPIO | 7 |
| LED 3 | GPIO | 6 |

Connect each LED through its own 220–330 ohm current-limiting resistor, with the LED cathode to GND.

## Test sequence

1. LED 1, LED 2, and LED 3 light one at a time.
2. All three LEDs light together.
3. A 440 Hz tone plays, followed by a 660 Hz tone.
4. The sequence repeats until power is removed.

Audio uses 16 kHz, 16-bit stereo I2S. Tone amplitude is initially moderate.

## MAX98357A checks

- Power the amplifier using the supply voltage supported by your breakout board and connect its GND to ESP32 GND.
- SD/EN must be in its enabled state (normally pulled high); do not leave it floating.
- Connect the speaker only to the amplifier's speaker output terminals. These outputs are bridge-tied; do not connect either speaker terminal to GND.
- If LEDs work but there is no sound, check SD/EN, amplifier power, common ground, speaker wiring, and L/R selection.

## Build and download

Every push to main starts the Build Hey Max Firmware workflow. Open the repository Actions tab, select the latest successful run, and download the artifact named Hey_Max-ESP32-S3-firmware.

The artifact contains hey_max.bin, bootloader.bin, and partition-table.bin. For a complete flash, use an ESP-IDF-compatible flashing tool and the flash offsets reported by the build. Do not flash the application binary at offset 0.
