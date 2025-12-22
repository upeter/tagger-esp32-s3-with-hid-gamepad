/*
 * SPDX-FileCopyrightText: 2021-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "usb/usb_host.h"

#define CLIENT_NUM_EVENT_MSG        5

typedef enum {
    ACTION_OPEN_DEV         = (1 << 0),
    ACTION_GET_DEV_INFO     = (1 << 1),
    ACTION_GET_DEV_DESC     = (1 << 2),
    ACTION_GET_CONFIG_DESC  = (1 << 3),
    ACTION_GET_STR_DESC     = (1 << 4),
    ACTION_CLOSE_DEV        = (1 << 5),
} action_t;

#define DEV_MAX_COUNT           128

// Simple descriptor header used to walk configuration descriptor
typedef struct {
    uint8_t bLength;
    uint8_t bDescriptorType;
} usb_desc_header_t;

// Descriptor type values from USB spec
#define USB_DESC_TYPE_INTERFACE     0x04
#define USB_DESC_TYPE_ENDPOINT      0x05

// Logitech F710 (XInput mode) VID/PID
#define F710_VENDOR_ID              0x046d
#define F710_PRODUCT_ID             0xc21f

typedef struct {
    usb_host_client_handle_t client_hdl;
    uint8_t dev_addr;
    usb_device_handle_t dev_hdl;
    uint8_t actions;
    uint16_t vid;
    uint16_t pid;

    // Gamepad/HID specific fields
    bool     is_f710;
    uint8_t  intf_num;
    uint8_t  in_ep_addr;
    uint16_t in_ep_mps;
    usb_transfer_t *in_transfer;
} usb_device_t;

typedef struct {
    struct {
        union {
            struct {
                uint8_t unhandled_devices: 1;   /**< Device has unhandled devices */
                uint8_t shutdown: 1;            /**<  */
                uint8_t reserved6: 6;           /**< Reserved */
            };
            uint8_t val;                        /**< Class drivers' flags value */
        } flags;                                /**< Class drivers' flags */
        usb_device_t device[DEV_MAX_COUNT];     /**< Class drivers' static array of devices */
    } mux_protected;                            /**< Mutex protected members. Must be protected by the Class mux_lock when accessed */

    struct {
        usb_host_client_handle_t client_hdl;
        SemaphoreHandle_t mux_lock;         /**< Mutex for protected members */
    } constant;                                 /**< Constant members. Do not change after installation thus do not require a critical section or mutex */
} class_driver_t;

static const char *TAG = "CLASS";
// Place the class driver object in static storage instead of the
// class task's stack to avoid stack overflows.
static class_driver_t s_driver_obj_storage = {};
static class_driver_t *s_driver_obj = &s_driver_obj_storage;

static void f710_transfer_cb(usb_transfer_t *transfer);

static void f710_log_report(const uint8_t *data, int length)
{
    if (length <= 0 || data == nullptr) {
        return;
    }

    // Log first few bytes in hex so the user can inspect the raw report
    char hex_buf[64] = {0};
    int pos = 0;
    int max_bytes = length < 8 ? length : 8;
    for (int i = 0; i < max_bytes && pos < (int)sizeof(hex_buf) - 3; i++) {
        int written = snprintf(&hex_buf[pos], sizeof(hex_buf) - pos, "%02X ", data[i]);
        if (written <= 0) {
            break;
        }
        pos += written;
    }
    ESP_LOGI(TAG, "F710 report len=%d bytes: %s", length, hex_buf);

    // F710 in XInput mode typically uses 16-bit axes. Try to interpret
    // a common layout so that stick movement is easy to see.
    if (length >= 12) {
        int16_t lx = (int16_t)((uint16_t)data[4] | ((uint16_t)data[5] << 8));
        int16_t ly = (int16_t)((uint16_t)data[6] | ((uint16_t)data[7] << 8));
        int16_t rx = (int16_t)((uint16_t)data[8] | ((uint16_t)data[9] << 8));
        int16_t ry = (int16_t)((uint16_t)data[10] | ((uint16_t)data[11] << 8));
        ESP_LOGI(TAG, "F710 sticks: LX=%d LY=%d RX=%d RY=%d", lx, ly, rx, ry);
    }
}

static void client_event_cb(const usb_host_client_event_msg_t *event_msg, void *arg)
{
    auto *driver_obj = static_cast<class_driver_t *>(arg);
    switch (event_msg->event) {
    case USB_HOST_CLIENT_EVENT_NEW_DEV:
        // Save the device address
        xSemaphoreTake(driver_obj->constant.mux_lock, portMAX_DELAY);
        driver_obj->mux_protected.device[event_msg->new_dev.address].dev_addr = event_msg->new_dev.address;
        driver_obj->mux_protected.device[event_msg->new_dev.address].dev_hdl = nullptr;
        // Open the device next
        driver_obj->mux_protected.device[event_msg->new_dev.address].actions |= ACTION_OPEN_DEV;
        // Set flag
        driver_obj->mux_protected.flags.unhandled_devices = 1;
        xSemaphoreGive(driver_obj->constant.mux_lock);
        break;
    case USB_HOST_CLIENT_EVENT_DEV_GONE:
        // Cancel any other actions and close the device next
        xSemaphoreTake(driver_obj->constant.mux_lock, portMAX_DELAY);
        for (uint8_t i = 0; i < DEV_MAX_COUNT; i++) {
            if (driver_obj->mux_protected.device[i].dev_hdl == event_msg->dev_gone.dev_hdl) {
                driver_obj->mux_protected.device[i].actions = ACTION_CLOSE_DEV;
                // Set flag
                driver_obj->mux_protected.flags.unhandled_devices = 1;
            }
        }
        xSemaphoreGive(driver_obj->constant.mux_lock);
        break;
    default:
        // Should never occur
        abort();
    }
}

static void action_open_dev(usb_device_t *device_obj)
{
    assert(device_obj->dev_addr != 0);
    ESP_LOGI(TAG, "Opening device at address %d", device_obj->dev_addr);
    ESP_ERROR_CHECK(usb_host_device_open(device_obj->client_hdl, device_obj->dev_addr, &device_obj->dev_hdl));
    // Get the device's information next
    device_obj->actions |= ACTION_GET_DEV_INFO;
}

static void action_get_info(usb_device_t *device_obj)
{
    assert(device_obj->dev_hdl != nullptr);
    ESP_LOGI(TAG, "Getting device information");
    usb_device_info_t dev_info;
    ESP_ERROR_CHECK(usb_host_device_info(device_obj->dev_hdl, &dev_info));
    ESP_LOGI(TAG, "\t%s speed", (char *[]) {
        (char *)"Low", (char *)"Full", (char *)"High"
    }[dev_info.speed]);
    ESP_LOGI(TAG, "\tParent info:");
    if (dev_info.parent.dev_hdl) {
        usb_device_info_t parent_dev_info;
        ESP_ERROR_CHECK(usb_host_device_info(dev_info.parent.dev_hdl, &parent_dev_info));
        ESP_LOGI(TAG, "\t\tBus addr: %d", parent_dev_info.dev_addr);
        ESP_LOGI(TAG, "\t\tPort: %d", dev_info.parent.port_num);

    } else {
        ESP_LOGI(TAG, "\t\tPort: ROOT");
    }
    ESP_LOGI(TAG, "\tbConfigurationValue %d", dev_info.bConfigurationValue);
    // Get the device descriptor next
    device_obj->actions |= ACTION_GET_DEV_DESC;
}

static void action_get_dev_desc(usb_device_t *device_obj)
{
    assert(device_obj->dev_hdl != nullptr);
    ESP_LOGI(TAG, "Getting device descriptor");
    const usb_device_desc_t *dev_desc;
    ESP_ERROR_CHECK(usb_host_get_device_descriptor(device_obj->dev_hdl, &dev_desc));
    usb_print_device_descriptor(dev_desc);

    device_obj->vid = dev_desc->idVendor;
    device_obj->pid = dev_desc->idProduct;
    if (device_obj->vid == F710_VENDOR_ID && device_obj->pid == F710_PRODUCT_ID) {
        device_obj->is_f710 = true;
        ESP_LOGI(TAG, "Detected Logitech F710 gamepad (VID=0x%04x, PID=0x%04x)", device_obj->vid, device_obj->pid);
    } else {
        device_obj->is_f710 = false;
    }
    // Get the device's config descriptor next
    device_obj->actions |= ACTION_GET_CONFIG_DESC;
}

static void action_get_config_desc(usb_device_t *device_obj)
{
    assert(device_obj->dev_hdl != nullptr);
    ESP_LOGI(TAG, "Getting config descriptor");
    const usb_config_desc_t *config_desc;
    ESP_ERROR_CHECK(usb_host_get_active_config_descriptor(device_obj->dev_hdl, &config_desc));
    usb_print_config_descriptor(config_desc, nullptr);
    if (device_obj->is_f710) {
        // Try to locate an interrupt IN endpoint for the gamepad and
        // start polling for HID reports.
        const uint8_t *p = reinterpret_cast<const uint8_t *>(config_desc);
        const uint8_t *end = p + config_desc->wTotalLength;

        // Skip the configuration descriptor itself
        if (config_desc->bLength <= config_desc->wTotalLength) {
            p += config_desc->bLength;
        }

        uint8_t current_intf = 0;
        bool found_ep = false;

        while (p + sizeof(usb_desc_header_t) <= end) {
            auto *hdr = reinterpret_cast<const usb_desc_header_t *>(p);
            if (hdr->bLength < sizeof(usb_desc_header_t)) {
                break;
            }

            if (hdr->bDescriptorType == USB_DESC_TYPE_INTERFACE && hdr->bLength >= 9) {
                // Standard interface descriptor layout
                current_intf = p[2];
            } else if (hdr->bDescriptorType == USB_DESC_TYPE_ENDPOINT && hdr->bLength >= 7) {
                uint8_t ep_addr = p[2];
                uint8_t bm_attr = p[3];
                uint16_t mps = (uint16_t)p[4] | ((uint16_t)p[5] << 8);

                // Interrupt IN endpoint: bit7 of ep_addr == 1, type bits 0-1 == 3
                if ((ep_addr & 0x80) && ((bm_attr & 0x3) == 0x3)) {
                    device_obj->intf_num = current_intf;
                    device_obj->in_ep_addr = ep_addr;
                    device_obj->in_ep_mps = mps;
                    found_ep = true;
                    ESP_LOGI(TAG, "F710: using interface %u, EP 0x%02x, MPS %u", current_intf, ep_addr, (unsigned)mps);
                    break;
                }
            }

            p += hdr->bLength;
        }

        if (found_ep) {
            esp_err_t err = usb_host_interface_claim(device_obj->client_hdl, device_obj->dev_hdl, device_obj->intf_num, 0);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "F710: usb_host_interface_claim failed: %d", (int)err);
            } else {
                usb_transfer_t *xfer = nullptr;
                err = usb_host_transfer_alloc(device_obj->in_ep_mps, 0, &xfer);
                if (err != ESP_OK || xfer == nullptr) {
                    ESP_LOGE(TAG, "F710: usb_host_transfer_alloc failed: %d", (int)err);
                } else {
                    device_obj->in_transfer = xfer;
                    xfer->device_handle = device_obj->dev_hdl;
                    xfer->bEndpointAddress = device_obj->in_ep_addr;
                    xfer->callback = f710_transfer_cb;
                    xfer->context = device_obj;
                    xfer->num_bytes = device_obj->in_ep_mps;
                    xfer->timeout_ms = 0; // No explicit timeout for interrupt polling

                    err = usb_host_transfer_submit(xfer);
                    if (err != ESP_OK) {
                        ESP_LOGE(TAG, "F710: usb_host_transfer_submit failed: %d", (int)err);
                    } else {
                        ESP_LOGI(TAG, "F710: started polling for HID reports");
                    }
                }
            }
        } else {
            ESP_LOGW(TAG, "F710: no suitable interrupt IN endpoint found");
        }
    }
    // Get the device's string descriptors next
    device_obj->actions |= ACTION_GET_STR_DESC;
}

static void action_get_str_desc(usb_device_t *device_obj)
{
    assert(device_obj->dev_hdl != nullptr);
    usb_device_info_t dev_info;
    ESP_ERROR_CHECK(usb_host_device_info(device_obj->dev_hdl, &dev_info));
    if (dev_info.str_desc_manufacturer) {
        ESP_LOGI(TAG, "Getting Manufacturer string descriptor");
        usb_print_string_descriptor(dev_info.str_desc_manufacturer);
    }
    if (dev_info.str_desc_product) {
        ESP_LOGI(TAG, "Getting Product string descriptor");
        usb_print_string_descriptor(dev_info.str_desc_product);
    }
    if (dev_info.str_desc_serial_num) {
        ESP_LOGI(TAG, "Getting Serial Number string descriptor");
        usb_print_string_descriptor(dev_info.str_desc_serial_num);
    }
}

static void action_close_dev(usb_device_t *device_obj)
{
    if (device_obj->is_f710) {
        if (device_obj->in_transfer != nullptr) {
            usb_host_transfer_free(device_obj->in_transfer);
            device_obj->in_transfer = nullptr;
        }
        if (device_obj->dev_hdl != nullptr) {
            // Release claimed interface if it was claimed
            usb_host_interface_release(device_obj->client_hdl, device_obj->dev_hdl, device_obj->intf_num);
        }
        device_obj->is_f710 = false;
    }

    ESP_ERROR_CHECK(usb_host_device_close(device_obj->client_hdl, device_obj->dev_hdl));
    device_obj->dev_hdl = nullptr;
    device_obj->dev_addr = 0;
}

static void class_driver_device_handle(usb_device_t *device_obj)
{
    uint8_t actions = device_obj->actions;
    device_obj->actions = 0;

    while (actions) {
        if (actions & ACTION_OPEN_DEV) {
            action_open_dev(device_obj);
        }
        if (actions & ACTION_GET_DEV_INFO) {
            action_get_info(device_obj);
        }
        if (actions & ACTION_GET_DEV_DESC) {
            action_get_dev_desc(device_obj);
        }
        if (actions & ACTION_GET_CONFIG_DESC) {
            action_get_config_desc(device_obj);
        }
        if (actions & ACTION_GET_STR_DESC) {
            action_get_str_desc(device_obj);
        }
        if (actions & ACTION_CLOSE_DEV) {
            action_close_dev(device_obj);
        }

        actions = device_obj->actions;
        device_obj->actions = 0;
    }
}

void class_driver_task(void *arg)
{
    class_driver_t *driver_obj = s_driver_obj;
    usb_host_client_handle_t class_driver_client_hdl = nullptr;

    ESP_LOGI(TAG, "Registering Client");

    SemaphoreHandle_t mux_lock = xSemaphoreCreateMutex();
    if (mux_lock == nullptr) {
        ESP_LOGE(TAG, "Unable to create class driver mutex");
        vTaskSuspend(nullptr);
        return;
    }

    usb_host_client_config_t client_config = {
        .is_synchronous = false,    //Synchronous clients currently not supported. Set this to false
        .max_num_event_msg = CLIENT_NUM_EVENT_MSG,
        .async = {
            .client_event_callback = client_event_cb,
            .callback_arg = (void *)driver_obj,
        },
    };
    ESP_ERROR_CHECK(usb_host_client_register(&client_config, &class_driver_client_hdl));

    driver_obj->constant.mux_lock = mux_lock;
    driver_obj->constant.client_hdl = class_driver_client_hdl;

    for (uint8_t i = 0; i < DEV_MAX_COUNT; i++) {
        driver_obj->mux_protected.device[i].client_hdl = class_driver_client_hdl;
    }

    while (true) {
        // Driver has unhandled devices, handle all devices first
        if (driver_obj->mux_protected.flags.unhandled_devices) {
            xSemaphoreTake(driver_obj->constant.mux_lock, portMAX_DELAY);
            for (uint8_t i = 0; i < DEV_MAX_COUNT; i++) {
                if (driver_obj->mux_protected.device[i].actions) {
                    class_driver_device_handle(&driver_obj->mux_protected.device[i]);
                }
            }
            driver_obj->mux_protected.flags.unhandled_devices = 0;
            xSemaphoreGive(driver_obj->constant.mux_lock);
        } else {
            // Driver is active, handle client events
            if (driver_obj->mux_protected.flags.shutdown == 0) {
                usb_host_client_handle_events(class_driver_client_hdl, portMAX_DELAY);
            } else {
                // Shutdown the driver
                break;
            }
        }
    }

    ESP_LOGI(TAG, "Deregistering Class Client");
    ESP_ERROR_CHECK(usb_host_client_deregister(class_driver_client_hdl));
    if (mux_lock != nullptr) {
        vSemaphoreDelete(mux_lock);
    }
    vTaskSuspend(nullptr);
}

void class_driver_client_deregister(void)
{
    // Mark all opened devices
    xSemaphoreTake(s_driver_obj->constant.mux_lock, portMAX_DELAY);
    for (uint8_t i = 0; i < DEV_MAX_COUNT; i++) {
        if (s_driver_obj->mux_protected.device[i].dev_hdl != nullptr) {
            // Mark device to close
            s_driver_obj->mux_protected.device[i].actions |= ACTION_CLOSE_DEV;
            // Set flag
            s_driver_obj->mux_protected.flags.unhandled_devices = 1;
        }
    }
    s_driver_obj->mux_protected.flags.shutdown = 1;
    xSemaphoreGive(s_driver_obj->constant.mux_lock);

    // Unblock, exit the loop and proceed to deregister client
    ESP_ERROR_CHECK(usb_host_client_unblock(s_driver_obj->constant.client_hdl));
}

static void f710_transfer_cb(usb_transfer_t *transfer)
{
    if (transfer == nullptr) {
        return;
    }

    auto *device_obj = static_cast<usb_device_t *>(transfer->context);
    if (device_obj == nullptr || !device_obj->is_f710) {
        return;
    }

    if (transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
        f710_log_report(transfer->data_buffer, transfer->actual_num_bytes);
    } else {
        ESP_LOGW(TAG, "F710: transfer status %d", (int)transfer->status);
    }

    // Keep polling while the device is still open and the driver
    // has not been asked to shut down.
    if (device_obj->dev_hdl != nullptr && s_driver_obj != nullptr && s_driver_obj->mux_protected.flags.shutdown == 0) {
        esp_err_t err = usb_host_transfer_submit(transfer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "F710: failed to resubmit transfer: %d", (int)err);
        }
    }
}
