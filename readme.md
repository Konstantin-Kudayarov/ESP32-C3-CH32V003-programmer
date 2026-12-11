# ESP32-C3-CH32V003-programmer

A lightweight wireless programmer for the **CH32V003** featuring a built-in Web UI, designed for ESP32 MCUs.
Built on top of [minichlink](https://github.com/cnlohr/ch32fun/tree/master/minichlink) and the [ESP32-S2 programmer](https://github.com/cnlohr/esp32s2-cookbook/tree/master/ch32v003programmer) by cnlohr.

<img src="assets/img.png" />

## Hardware Setup & Wiring

1. **Pull-up Resistor:** Add a **5kΩ–10kΩ pull-up resistor** between the chosen SWIO GPIO pin and 3.3V.
2. **Target Connection:** Connect your CH32V003 target board using **+3.3V**, **GND**, and the **SWIO** line.
3. **Tested Hardware:** Verified and tested on the **ESP32-C3 SuperMini** (should work on other ESP32 variants with minor pin adjustments).

The SWIO pin is defined by `SWIO_PIN` in `main.cpp` (default: GPIO7). The programmer initializes the pin as an input with a pull-up before switching to the one-wire protocol, so the line idles high and the target is not disturbed during boot.

## How It Works

The ESP32 talks to the CH32V003 over a single-wire SWIO (RISC-V Debug Module) interface. Instead of blindly using a fixed timing value, the firmware performs an **automatic timing calibration**:

- `get_t1coeff` / `set_t1coeff` — read or set the SWIO timing coefficient (valid range 2–20).
- `get_link_tcoeffs` — sweeps all coefficients 2–20 and returns the list of values at which the target responds.
- `get_best_link_coeff` — takes the list of working coefficients and picks the one from the middle of the longest contiguous run (the most robust region of the timing window).
- `connect` — runs a full calibration: first it looks for a coefficient with **good** link quality (stress patterns of `0x00`, `0xFF`, `0x55`, `0xAA`, `0x0F`, `0xF0`, etc. written to and read back from the target's DATA0 register); if none is found, it falls back to a coefficient with **average** quality. The chosen coefficient is applied automatically.

Before any operation the programmer checks the core state via `DMSTATUS` and, if the core is running, it **halts it** through the Debug Module (`dmactive=1`, `haltreq=1`) and waits for the `allhalted` bit. This makes flashing safe regardless of what the target was doing.

## Build & Installation

1. Open the project in [PlatformIO](https://platformio.org).
2. **Configure Wi-Fi:** Set your Wi-Fi credentials in the `KSettings` struct at the top of `main.cpp`. If the STA connection fails (or the credentials are left as-is), the ESP32 falls back to Access Point mode and starts its own AP with the SSID/password from the same struct.
3. **Flash:** Compile and upload the firmware to your ESP32. **Important:** Don't forget to build and upload the **LittleFS** filesystem image as well, otherwise the Web UI won't load (the root page is served from `/web/index.html` on LittleFS).

mDNS is enabled, so once connected you can reach the UI at `http://ch32prog.local` (host name is set in `KSettings`).

## Usage (Web UI)

1. Connect your PC/phone to the same Wi-Fi network (or directly to the fallback AP) and navigate to `http://ch32prog.local` in your browser.
2. Click **Connect**. The ESP32 runs the timing calibration and, once the target is detected, the Status, Device ID, UID and chip parameters appear on the screen (the "Device params" row expands to show option bytes). Or click twice to get best quality.
3. Click **Upload firmware** and select your `.bin` firmware file. The web interface sends the file to the ESP32 in a single `POST /flash_firmware` request, as a **Base64**-encoded payload along with the **MD5 hash** of the original file.
4. **Integrity checks (before writing):**
   - The ESP32 decodes the Base64 payload and runs size checks: the firmware must be non-empty, at most 16 KB, and evenly aligned.
   - It then computes the **MD5 hash** of the raw decoded bytes and compares it against the `md5hash` sent by the browser (which was computed locally over the original file). If the hashes do not match, the ESP32 responds with an error and **nothing is written to the target** — this guarantees the firmware arrived over Wi-Fi without corruption.
5. **Writing the firmware.** If the hash check passes, the ESP32 writes the image to `0x08000000` in 64-byte blocks. The flashing flow is:
   - **Pre-check:** before writing each 64-byte block, the programmer reads it back and compares it against the desired data. If the block already contains the correct data (e.g. re-flashing the same firmware), it is **skipped** to save time and flash wear.
   - **Write:** only mismatching blocks are unlocked, erased and programmed.
   - **Post-check:** after each written block, it is **read back and verified** (with up to 8 retry reads) against the source buffer. A mismatch aborts the operation with a descriptive error.
6. The upload panel displays the result: either `Flash memory write complete successfull` or a detailed error message (for example, the address of the block that failed to read back). A status line at the bottom of the page shows the time of the last completed server command.

Every flash therefore includes **three independent layers of verification**: the MD5 check over the Wi-Fi transfer, the skip-if-identical pre-check, and the read-back post-check of every 64-byte block.

## Serial Interface & Debugging

Most debug logs and status messages are routed directly to the USB/Hardware Serial port. You can also interact with the programmer manually via Serial monitor using the following commands:

- `is_connected` — check if the target CH32V003 is responding (reads the Debug Module config register and verifies the `0x5AA5` key).
- `connect` — run automatic timing calibration and establish a connection.
- `get_device_id` — read the target chip's Device ID and 96-bit UID.
- `read_option_bytes` — dump current option bytes (read protection, USER bits, PD7/NRST mode, boot source, DATA0/DATA1, per-sector write protection).
- `get_t1coeff` / `set_t1coeff` — get or set the SWIO timing coefficient.
- `get_link_tcoeffs` / `get_best_link_coeff` — calibrate and find optimal SWIO timing values.
- `link_test_internal` — run a diagnostic sweep of all coefficients 2–20 with repeated connection checks, useful for debugging wiring and pull-up issues.

The serial console supports line editing (Backspace) and echoes typed characters, and error messages are printed in red for easy spotting