# Hey Max — Camaro Startup Sound

Clean, sound-only firmware for the ESP32-S3 and MAX98357A I2S amplifier.

## Hardware wiring

| MAX98357A | ESP32-S3 |
|---|---:|
| BCLK / BCK | GPIO 3 |
| LRC / WS | GPIO 4 |
| DIN | GPIO 2 |
| GND | GND |
| VIN | Supported amplifier supply |

Connect the speaker only to the MAX98357A speaker output terminals. The outputs are bridge-tied: do not connect either speaker terminal to GND.

**Important:** MAX98357A SD/EN must be held in its enabled state (normally pulled high). Do not leave SD/EN floating. Keep the amplifier and ESP32 grounds connected.

## Firmware behavior

- Plays `sounds/camaro-ss-loud_to use.mp3` once after boot.
- Converts the source to raw mono PCM16 at 48 kHz during the build.
- Outputs 48 kHz, 16-bit stereo Philips I2S.
- Uses a short fade-out at the end.
- Handles partial I2S writes without skipping the unwritten audio.
- No LEDs, no wake word, no AI, and no repeated playback.

## Build artifact

The GitHub Actions workflow builds an ESP32-S3 image and merges the bootloader, partition table, and application into one file:

`Hey_Max_Complete.bin`

Flash this single file at offset `0x0000`. Do not flash the application-only image at offset `0x0000`.

A successful cloud build confirms compilation and image merging. It does not prove the physical amplifier, SD/EN connection, speaker, or playback on the device.
