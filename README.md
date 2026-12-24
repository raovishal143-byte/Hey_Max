# Hey Max — Build #54 Reference Guide

This README documents the exact firmware source and behavior used by **Build #54**. Use it as the reference before making future changes to the Hey Max ESP32-S3 project.

## Build identity

| Item | Value |
|---|---|
| Project | Hey Max |
| GitHub repository | `raovishal143-byte/Hey_Max` |
| Reference branch | `build41-replacement-intro` |
| GitHub Actions build | [Build #54](https://github.com/raovishal143-byte/Hey_Max/actions/runs/51651235071) |
| Workflow run ID | `51651235071` |
| Source commit | `6f3ae3f49838acd2b2a696ade7ff80a7a410d566` |
| Build result | Success |
| Artifact | `Hey_Max-Build41-Replacement-Intro-Firmware` |
| Artifact ID | `17795130677` |
| Firmware filename | `Hey_Max_Complete.bin` |
| Flash address | `0x0000` |
| ESP-IDF | `v5.2.2` |
| Target | `esp32s3` |
| Flash configuration used for merge | 4 MB, DIO, 40 MHz |

**Build #54 is the known reference for the Camaro startup sound followed by the replacement Max intro.** Build #41 remains the functional baseline from which this branch was created; Build #54 adds the new intro sequence.

## Hardware and pin map

### MAX98357A audio amplifier

| MAX98357A pin | ESP32-S3 GPIO |
|---|---:|
| BCLK / BCK | GPIO 3 |
| LRC / WS | GPIO 4 |
| DIN | GPIO 2 |

### LEDs

| LED function | ESP32-S3 GPIO |
|---|---:|
| Internet/startup indicator | GPIO 8 |
| Breathing LED 1 | GPIO 6 |
| Breathing LED 2 | GPIO 7 |

Do not substitute the JARVIS or KITT pin maps; those are separate hardware projects.

## First-time Wi-Fi setup

1. Power on Hey Max with the firmware flashed.
2. If no hotspot SSID is saved, the ESP32 creates an open Wi-Fi access point named **Hey Max**.
3. On the phone, select **Hey Max** from the Wi-Fi list. The phone should display its captive-network sign-in prompt.
4. If the prompt does not appear automatically, open **http://192.168.4.1** while connected to the Hey Max network.
5. Enter the phone hotspot's exact Wi-Fi name (SSID) and password, then submit **Save Wi-Fi**.
6. Hey Max saves the credentials in ESP32 NVS and restarts.
7. It then connects to the saved hotspot automatically on later boots.

The setup AP is open and intended only for initial local provisioning. Captive-portal pop-ups are controlled by the phone operating system and are not guaranteed on every phone.

### Changing the saved hotspot

The current firmware starts the setup portal only when it cannot find a saved SSID. It does not provide a separate settings page to edit an existing saved network.

To provision a different hotspot, erase the ESP32 flash, then flash the combined firmware again. **Erasing flash also removes the saved Wi-Fi credentials and any other data stored in flash.**

Example commands (replace `COMx` with the actual serial port; install esptool first):

```bash
python -m esptool --chip esp32s3 -p COMx erase_flash
python -m esptool --chip esp32s3 -p COMx --baud 460800 write_flash 0x0000 Hey_Max_Complete.bin
```

On systems where esptool is invoked as a module, use `python -m esptool`. The exact serial port and baud rate depend on the computer and USB connection.

## Startup and LED behavior

1. GPIO 6 and GPIO 7 begin their synchronized breathing effect.
2. The firmware connects to the saved phone hotspot. If no SSID is saved, it starts the **Hey Max** setup access point instead.
3. After Wi-Fi obtains an IP address, the firmware checks actual internet reachability using Google's connectivity-check endpoint. A Wi-Fi connection alone does not trigger the sound sequence.
4. When the HTTP check succeeds, GPIO 8 turns ON.
5. The Camaro startup sound plays once.
6. After the Camaro sound finishes, firmware waits **3 seconds**.
7. The replacement `sounds/intro.mp3` then plays once.
8. A Wi-Fi reconnect during the same boot does not replay either sound sequence.

If the saved hotspot is unavailable, the firmware keeps attempting to reconnect. The internet watcher checks again while the device has an IP address; the startup sequence is guarded to run only once per boot.

### Breathing LEDs

- GPIO 6 and GPIO 7 use the same brightness value and phase; they breathe together, not alternately.
- One complete inhale/exhale cycle takes approximately **6 seconds** (about 3 seconds up and 3 seconds down).
- The requested brightness range is approximately **2% to 100%**.
- The task updates the LED duty about every 10 ms and uses a smoothstep curve to soften the transitions.

### GPIO 8

- GPIO 8 is OFF while the device is booting or only connected to Wi-Fi without verified internet.
- It turns ON after the HTTP internet check succeeds.
- It remains ON for the rest of that boot.

## Audio implementation

- Audio output: MAX98357A over I2S.
- I2S: 48,000 Hz, 16-bit stereo, Philips standard format.
- Firmware duplicates each mono PCM sample into left and right output channels.
- The Camaro source is converted during the GitHub Actions build to raw signed 16-bit little-endian, 48 kHz mono PCM at `main/startup.pcm`.
- The replacement `sounds/intro.mp3` is converted in the same way to `main/intro.pcm`.
- Both PCM files are embedded into the application using `main/CMakeLists.txt`.
- Camaro startup audio uses an 1800 ms fade-out.
- The replacement intro uses a 500 ms fade-out.
- Audio is sent in chunks through the I2S channel; the write routine handles partial writes rather than silently skipping the unwritten tail.

### Sound asset locations

- Camaro startup source: `sounds/camaro-ss-loud_to use.mp3`
- Replacement Max intro: `sounds/intro.mp3`

Keep the filename `intro.mp3` unchanged unless you also update the workflow conversion step. The workflow expects these exact paths.

## Firmware build and artifact

GitHub Actions workflow: `.github/workflows/build.yml`

Build #54 performs these steps:

1. Checks out the `build41-replacement-intro` branch.
2. Installs FFmpeg and converts both MP3 assets to 48 kHz mono signed 16-bit raw PCM.
3. Builds the ESP32-S3 application using ESP-IDF `v5.2.2`.
4. Installs esptool `4.7.0`.
5. Merges the bootloader, partition table, and application into one file:
   - Bootloader at `0x0000`
   - Partition table at `0x8000`
   - Application at `0x10000`
6. Uploads the single combined artifact named `Hey_Max-Build41-Replacement-Intro-Firmware`.

The merged `Hey_Max_Complete.bin` is flashed at **offset `0x0000`**. Do not flash the merged file at `0x10000`, and do not split it into separate bootloader, partition-table, and app files.

- [Open Build #54](https://github.com/raovishal143-byte/Hey_Max/actions/runs/51651235071)
- [Open the reference branch](https://github.com/raovishal143-byte/Hey_Max/tree/build41-replacement-intro)
- [Open the workflow file](.github/workflows/build.yml)
- [Open the main firmware source](main/main.c)

GitHub Actions artifacts have a retention period. If the Build #54 artifact expires, rerun the workflow from this reference branch to produce a fresh artifact from the same source commit, or use the recorded source commit to reproduce the build.

## Safe rules for future changes

- Start from the `build41-replacement-intro` branch or explicitly use the Build #54 source commit as the reference.
- Preserve the ESP32-S3 target and the GPIO assignments above unless the hardware wiring is intentionally changed.
- Preserve the saved-hotspot NVS behavior unless a new Wi-Fi provisioning flow is deliberately designed.
- Keep both audio files embedded and maintain the exact MP3 source paths unless the workflow and CMake file are updated together.
- Preserve the 3-second pause between the completed Camaro startup sound and the intro unless the requested sequence changes.
- Keep producing **one combined flash-ready `.bin`** with bootloader, partition table, and app, intended for offset `0x0000`.
- Do not mix in JARVIS or KITT source, pins, or hardware settings.
- A successful GitHub Actions build confirms compilation and artifact creation; it does not prove the firmware has been physically tested on the user's board. Confirm audio, LEDs, hotspot provisioning, and reconnection on the actual device after flashing.

## Reference files

- `main/main.c` — Wi-Fi provisioning, reconnect logic, internet check, LED effects, I2S playback, and startup sequence.
- `main/CMakeLists.txt` — embeds `startup.pcm` and `intro.pcm`.
- `.github/workflows/build.yml` — converts the MP3 files, builds the app, merges the binaries, and uploads the single flashable artifact.
- `sounds/` — original audio source files.
