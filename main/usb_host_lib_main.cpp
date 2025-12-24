/*
 * SPDX-FileCopyrightText: 2021-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "usb_host_app.h"

// Keep app_main as a small, Arduino-style setup entry point
// that delegates all USB host logic to usb_host_app_start.
extern "C" void app_main(void)
{
    usb_host_app_start();
}
