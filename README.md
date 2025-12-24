| Supported Targets | ESP32-S3 |
| ----------------- | -------- |

# Logitech F710 USB Host Gamepad (ESP32‑S3)

This project turns an ESP32‑S3 into a USB host for a Logitech F710 gamepad (XInput mode). It builds on ESP‑IDF's USB Host Library but adds a dedicated class driver and a PS4‑style gamepad abstraction so that your application can react to inputs via a simple callback API, similar to Arduino.

## Project Goals

- Use the ESP32‑S3 native USB‑OTG peripheral in **host** mode.
- Detect and talk to a **Logitech F710** in XInput mode (VID `0x046d`, PID `0xc21f`).
- Continuously read HID input reports over an interrupt IN endpoint.
- Decode axes, D‑pad, buttons, and triggers into a **typed API**:
  - Combined PS4/F710 names, e.g. `Triangle_Y`, `Square_X`, `L1_LB`, `R2_RT`.
  - Stick values as normalized `uint8_t` in `[0, 255]`.
- Provide a **callback‑based interface** to easily trigger behavior from F710 input.
- Keep `app_main` tiny and Arduino‑like, with all USB host details isolated.

## Architecture

- [main/main.cpp](main/main.cpp)
  - Minimal ESP‑IDF entry point:
    ```cpp
    extern "C" void app_main(void)
    {
        usb_host_app_start();
    }
    ```

- [main/usb_host_app.cpp](main/usb_host_app.cpp)
  - All USB host logic:
    - Installs and uninstalls the USB Host Library.
    - Starts the host lib task and the custom class driver task.
    - Sets up a GPIO (BOOT button) to request shutdown.
    - Waits for a "quit" event and then shuts down cleanly.
    - Registers an **F710 example callback** that logs stick movement and a sample button (RB).

- [main/class_driver.cpp](main/class_driver.cpp)
  - Custom USB host **class driver** for HID gamepads:
    - Registers as a USB host client.
    - Detects devices by VID/PID and finds an interrupt IN endpoint.
    - Claims the appropriate interface and continuously submits `usb_transfer_t` requests.
    - On each completed transfer, forwards the raw HID report to `F710_handleReport(...)`.

- [main/f710_gamepad.h](main/f710_gamepad.h), [main/f710_gamepad.cpp](main/f710_gamepad.cpp)
  - F710‑specific decoding and high‑level API:
    - Decodes XInput‑style reports into an `F710State` structure.
    - Provides `F710Class F710` with convenient getters:
      - Sticks: `LStickX_LX()`, `LStickY_LY()`, `RStickX_RX()`, `RStickY_RY()` → `uint8_t`.
      - D‑pad and buttons: `Triangle_Y()`, `Square_X()`, `Cross_A()`, `Circle_B()`, `L1_LB()`, `R2_RT()`, etc.
    - Callback API:
      - `F710.attach(F710NotifyCallback cb);` where `cb(const F710State &state)` is called on every report.
    - Optional verbose decoding log:
      - `F710.setVerboseReportLogging(true);` prints raw bytes, axes, and active buttons on each report.

## Usage

### Hardware

- ESP32‑S3 development board with USB‑OTG support.
- Logitech F710 gamepad in **XInput mode** (switch on the back set to `X`).
- USB‑C/USB‑OTG wiring according to your ESP32‑S3 board's documentation.

### Configure

From the project root:

```bash
idf.py menuconfig
```

Relevant options:

- USB Host stack configuration (defaults are usually fine).
- GPIO for the **quit button** (`CONFIG_APP_QUIT_PIN`). Pressing this button requests a clean shutdown.

### Build and Flash

```bash
idf.py -p /dev/tty.usbserial-XXXX flash monitor
```

Replace the port with your board's serial device. Exit the monitor with `Ctrl-]`.

On startup you should see logs from:

- `USB host lib` – host library install and teardown.
- `CLASS` – class driver events and F710 detection.
- `F710` / `F710_CB` – decoded HID reports and example callback output.

### Reacting to Gamepad Input

By default, [main/usb_host_app.cpp](main/usb_host_app.cpp) registers an example callback:

```cpp
static void f710_example_callback(const F710State &state)
{
    uint8_t lx = F710.LStickX_LX();
    uint8_t ly = F710.LStickY_LY();
    uint8_t rx = F710.RStickX_RX();
    uint8_t ry = F710.RStickY_RY();

    if (lx != 128 || ly != 128 || rx != 128 || ry != 128) {
        ESP_LOGI("F710_CB", "Sticks: LX=%u LY=%u RX=%u RY=%u",
                 (unsigned)lx, (unsigned)ly, (unsigned)rx, (unsigned)ry);
    }

    if (F710.R1_RB()) {
        ESP_LOGI("F710_CB", "RB Pressed");
    }
}
```

You can replace this with your own logic, for example mapping sticks and buttons to tank steering or other application behavior.

## Notes

- The design intentionally keeps `app_main` in [main/main.cpp](main/main.cpp) very small, mirroring an Arduino‑style `setup()` and delegating all USB host details to [main/usb_host_app.cpp](main/usb_host_app.cpp).
- The F710 abstraction is designed so the same logical gamepad API can later be reused in an Arduino project or with other controllers (e.g., PS4) by keeping method names consistent.
