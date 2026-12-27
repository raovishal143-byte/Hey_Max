# Hey Max — JARVIS Foundation Restart

## Restart decision

This branch is a clean restart from the known Hey Max Build #54 baseline. The experimental wake-word/TFLite work remains on its original branch and is not deleted or merged.

The firmware architecture will follow the proven XiaoZhi/JARVIS approach for device lifecycle, audio streaming, Wi-Fi provisioning, and assistant state handling. Hey Max-specific hardware, Gemini integration, wake phrase, and indicators remain project requirements.

## Foundation port in progress

- XiaoZhi fork branch: `raovishal143-byte/xiaozhi-esp32:hey-max-foundation`.
- Builder branch: `raovishal143-byte/S3_xiaozhi-builder:hey-max-foundation`.
- A dedicated `hey-max-esp32-s3-mini` board definition has been added. It uses the Hey Max microphone/speaker pins and deliberately does not reuse the JARVIS board's KITT scanner, which occupied GPIOs that conflict with the Hey Max microphone.
- The first builder attempt exposed a workflow-only verification error (the push event has no workflow_dispatch inputs); that reference was corrected. The next foundation build is running separately.

## Backend boundary

The XiaoZhi/JARVIS framework supplies the device/audio/state foundation, but its normal WebSocket/MQTT server path is not the same as direct Gemini API access. Hey Max must retain a direct Gemini client using the user's own API key. Do not silently substitute the xiaozhi.me server or introduce a paid server dependency.

## Fixed hardware requirements

- Target: ESP32-S3 Mini (confirm actual flash/PSRAM capacity from the board before enabling memory-heavy features).
- INMP441 microphone: SD/DIN GPIO11, SCK/BCLK GPIO12, WS GPIO13; L/R tied to GND for left channel.
- MAX98357A speaker: BCLK GPIO3, LRC/WS GPIO4, DIN GPIO2.
- Status indicator: GPIO8.
- Synchronized breathing indicators: GPIO6 and GPIO7, 6-second cycle, approximately 2–100% brightness.
- No external LED on GPIO2; GPIO2 is reserved for MAX98357A DIN.

## Assistant requirements

- Wake phrase: “Hey Max”.
- No voice enrollment; intended to respond to different speakers. Real-world speaker/accent testing is required before claiming broad reliability.
- Gemini API using the user's own key, entered through device setup; never commit the key to source control.
- Text response mode first; male voice and natural Indian Hinglish are desired for the later speech-output stage.
- Capture up to 20 seconds and stop after approximately 1.2 seconds of silence.
- No music playback feature.
- No recurring paid server dependency is to be introduced without explicit approval.

## Implementation sequence and acceptance gates

1. **Foundation and board compatibility**
   - Pin down the exact ESP32-S3 module flash and PSRAM configuration.
   - Build the XiaoZhi/JARVIS-derived firmware for the actual ESP32-S3 Mini target.
   - Verify boot, Wi-Fi provisioning, and reconnect behavior.
   - Gate: clean reproducible build and correct target/partition configuration.

2. **Audio hardware**
   - Configure the INMP441 capture path and MAX98357A playback path using the fixed pins above.
   - Verify microphone sample rate, channel selection, sample levels, and speaker playback independently.
   - Gate: clean audio capture and playback without crackle, channel errors, or underruns.

3. **Hey Max wake detection**
   - First stabilize the audio frontend and continuous capture path.
   - Reuse the trained Hey Max model only after its preprocessing is reproduced and compared against the training implementation.
   - Gate: repeatable on-device detections, false-trigger checks, and tests with multiple speakers. Do not claim universal speaker support from synthetic validation accuracy alone.

4. **Gemini conversation**
   - Store the API key in NVS, not in source or build artifacts.
   - Send captured command audio to Gemini only after local wake detection.
   - Enforce the 20-second maximum and silence-stop behavior.
   - Gate: verified request/response cycle and clear handling of network/API errors.

5. **Voice and status indicators**
   - Add speech output after text responses are stable.
   - Implement GPIO8 status and synchronized GPIO6/GPIO7 breathing without conflicting with audio pins.
   - Gate: state changes match startup, standby, listening, processing, and speaking.

6. **Release**
   - Run a clean build from the restart branch.
   - Merge bootloader at 0x0000, partition table at 0x8000, and application at 0x10000 into one combined image.
   - Verify artifact existence, size, SHA-256, and flash layout before calling it test-ready.

## Engineering rules

- Do not modify the Build #54 baseline or the existing experimental branch.
- Do not make multiple speculative fixes in one build cycle.
- Do not treat compilation as proof of runtime functionality.
- Keep each stage independently testable and record its evidence.
- Do not provide an interim image as the final test firmware.
