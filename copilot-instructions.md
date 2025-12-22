# Copilot Project Instructions

- This is an ESP-IDF project (ESP-IDF 5.5.1, path: `~/esp/v5.5.1/esp-idf`).
- The main application and USB class driver are written in C++:
  - `main/usb_host_lib_main.cpp` (contains `extern "C" void app_main()`)
  - `main/class_driver.cpp`
- `main/CMakeLists.txt` already references the `.cpp` sources; do not reintroduce `.c` versions.
- When suggesting build or run commands, prefer:
  - `cd ~/development/arduino/projects/smt32/logitech710/f710_usb_host`
  - `source ~/esp/v5.5.1/esp-idf/export.sh`
  - `idf.py build`, `idf.py flash`, `idf.py monitor` as appropriate.
- Treat `usb_host_lib_main.cpp` and `class_driver.cpp` as the authoritative reference implementations for USB host/class behaviour; keep their C++ public behaviour equivalent to the original ESP-IDF C examples unless explicitly asked to refactor.
