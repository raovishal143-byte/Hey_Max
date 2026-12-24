# Hey Max — Wi-Fi-triggered Camaro Startup

ESP32-S3 + MAX98357A firmware, based on the known-good Build #27 audio implementation.

## Hardware
| MAX98357A | ESP32-S3 |
|---|---:|
| BCLK / BCK | GPIO 3 |
| LRC / WS | GPIO 4 |
| DIN | GPIO 2 |

| LED | ESP32-S3 |
|---|---:|
| Startup indicator | GPIO 8 |
| Breathing indicators | GPIO 6 and GPIO 7 |

## Wi-Fi setup
- On first boot, Hey Max creates a temporary, password-free Wi-Fi network named **Hey Max**.
- Tap **Hey Max** in your phone Wi-Fi list. The phone should offer to open the captive setup page automatically; if it does not, open **http://192.168.4.1** manually. No setup password is required. Hey Max runs wildcard DNS and redirects common Android, iPhone, and Windows captive-portal checks to its setup page, so the phone should offer to open the login page automatically. If your phone does not show the pop-up, open **http://192.168.4.1** manually.
- Enter your phone hotspot's exact network name (SSID) and password.
- Hey Max saves these credentials in local ESP32 NVS flash and restarts.
- On later boots it automatically connects to the saved hotspot. No need to enter the credentials again while the hotspot name and password remain unchanged.
- The setup portal is only started when no saved SSID exists. To change saved hotspot details, erase NVS / erase flash and provision again.
- Captive-portal pop-ups depend on the phone OS and its connectivity-check settings; the local address remains the fallback.

## Startup behavior
- GPIO 6 and GPIO 7 breathe together, synchronized, with a smooth 6-second full cycle and a 2%-to-100% PWM range.
- GPIO 8 stays OFF until an HTTP internet reachability check succeeds.
- Once internet is confirmed after boot, GPIO 8 turns ON and the Camaro startup sound plays once.
- A Wi-Fi reconnect does not replay the startup sound during the same boot.
- If the hotspot is temporarily unavailable, the ESP32 keeps retrying the saved network.

## Audio
- Preserves Build #27's embedded Camaro PCM source, 48 kHz, 16-bit stereo Philips I2S, MAX98357A pins, chunked writes, and 1800 ms fade-out.
- The workflow merges bootloader, partition table, and application into **Hey_Max_Complete.bin**.
- Flash this one combined file at offset **0x0000**.


## Startup sound sequence — Build 41 + Max intro

After internet connectivity is confirmed, GPIO8 turns ON and the embedded Camaro startup sound plays once. After the Camaro sound has completely finished, firmware waits **3 seconds**, then plays **`sounds/Max intro.mp3`** once. The intro is converted to 48 kHz, 16-bit mono PCM during the GitHub Actions build and embedded in the firmware. Both sounds play locally through the MAX98357A speaker; no network streaming is needed for startup audio.


Build 41 baseline extended with Max intro audio. The firmware plays the Camaro startup sound, waits 3 seconds after it ends, then plays `Max intro.mp3` once.
