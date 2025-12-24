/*
 * USB host application logic for the Logitech F710 example.
 *
 * This file contains all the USB host setup, tasks, ISR and
 * callback wiring so that the main entry point can stay small
 * and focused on high-level setup.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_intr_alloc.h"
#include "usb/usb_host.h"
#include "driver/gpio.h"

#include "f710_gamepad.h"
#include "usb_host_app.h"

#define HOST_LIB_TASK_PRIORITY    2
#define CLASS_TASK_PRIORITY       3
#define APP_QUIT_PIN              CONFIG_APP_QUIT_PIN

#ifdef CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
#define ENABLE_ENUM_FILTER_CALLBACK
#endif // CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK

extern void class_driver_task(void *arg);
extern void class_driver_client_deregister(void);

static const char *TAG = "USB host lib";

QueueHandle_t app_event_queue = nullptr;

/**
 * @brief APP event group
 *
 * APP_EVENT            - General event, which is APP_QUIT_PIN press event in this example.
 */
typedef enum {
    APP_EVENT = 0,
} app_event_group_t;

/**
 * @brief APP event queue
 *
 * This event is used for delivering events from callback to a task.
 */
typedef struct {
    app_event_group_t event_group;
} app_event_queue_t;

/**
 * @brief BOOT button pressed callback
 *
 * Signal application to exit the Host lib task
 *
 * @param[in] arg Unused
 */
static void gpio_cb(void *arg)
{
    const app_event_queue_t evt_queue = {
        APP_EVENT,
    };

    BaseType_t xTaskWoken = pdFALSE;

    if (app_event_queue) {
        xQueueSendFromISR(app_event_queue, &evt_queue, &xTaskWoken);
    }

    if (xTaskWoken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

/**
 * @brief Set configuration callback
 *
 * Set the USB device configuration during the enumeration process, must be enabled in the menuconfig
 *
 * @note bConfigurationValue starts at index 1
 *
 * @param[in] dev_desc device descriptor of the USB device currently being enumerated
 * @param[out] bConfigurationValue configuration descriptor index, that will be user for enumeration
 *
 * @return bool
 * - true:  USB device will be enumerated
 * - false: USB device will not be enumerated
 */
#ifdef ENABLE_ENUM_FILTER_CALLBACK
static bool set_config_cb(const usb_device_desc_t *dev_desc, uint8_t *bConfigurationValue)
{
    // If the USB device has more than one configuration, set the second configuration
    if (dev_desc->bNumConfigurations > 1) {
        *bConfigurationValue = 2;
    } else {
        *bConfigurationValue = 1;
    }

    // Return true to enumerate the USB device
    return true;
}
#endif // ENABLE_ENUM_FILTER_CALLBACK

/**
 * @brief Start USB Host install and handle common USB host library events while app pin not low
 *
 * @param[in] arg  Not used
 */
static void usb_host_lib_task(void *arg)
{
    ESP_LOGI(TAG, "Installing USB Host Library");
    usb_host_config_t host_config = {};
    host_config.skip_phy_setup = false;
    host_config.intr_flags = ESP_INTR_FLAG_LEVEL1;
#ifdef ENABLE_ENUM_FILTER_CALLBACK
    host_config.enum_filter_cb = set_config_cb;
#endif // ENABLE_ENUM_FILTER_CALLBACK
    host_config.peripheral_map = BIT0;
    ESP_ERROR_CHECK(usb_host_install(&host_config));
    ESP_LOGI(TAG, "USB Host installed with peripheral map 0x%x", host_config.peripheral_map);

    //Signalize the app_main, the USB host library has been installed
    xTaskNotifyGive(static_cast<TaskHandle_t>(arg));

    bool has_clients = true;
    bool has_devices = false;
    while (has_clients) {
        uint32_t event_flags;
        ESP_ERROR_CHECK(usb_host_lib_handle_events(portMAX_DELAY, &event_flags));
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            ESP_LOGI(TAG, "Get FLAGS_NO_CLIENTS");
            if (ESP_OK == usb_host_device_free_all()) {
                ESP_LOGI(TAG, "All devices marked as free, no need to wait FLAGS_ALL_FREE event");
                has_clients = false;
            } else {
                ESP_LOGI(TAG, "Wait for the FLAGS_ALL_FREE");
                has_devices = true;
            }
        }
        if (has_devices && event_flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) {
            ESP_LOGI(TAG, "Get FLAGS_ALL_FREE");
            has_clients = false;
        }
    }
    ESP_LOGI(TAG, "No more clients and devices, uninstall USB Host library");

    //Uninstall the USB Host Library
    ESP_ERROR_CHECK(usb_host_uninstall());
    vTaskSuspend(nullptr);
}

// Example callback for the Logitech F710. This is invoked on every
// HID report and simply logs stick movements when they deviate from
// the centred position.
static void f710_example_callback(const F710State &state)
{
    // Normalized stick values from 0..255 (128 = centre)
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

// Wait for the application quit event from the BOOT button.
static void wait_for_quit_event(app_event_queue_t &evt_queue)
{
    while (true) {
        if (xQueueReceive(app_event_queue, &evt_queue, portMAX_DELAY)) {
            if (APP_EVENT == evt_queue.event_group) {
                // User pressed button
                usb_host_lib_info_t lib_info;
                ESP_ERROR_CHECK(usb_host_lib_info(&lib_info));
                if (lib_info.num_devices != 0) {
                    ESP_LOGW(TAG, "Shutdown with attached devices.");
                }
                // End while cycle
                break;
            }
        }
    }
}

// Perform graceful shutdown once the quit event has been received.
static void shutdown_usb_host_app(TaskHandle_t class_driver_task_hdl,
                                  TaskHandle_t host_lib_task_hdl)
{
    // Deregister client
    class_driver_client_deregister();
    vTaskDelay(10);

    // Delete the tasks
    vTaskDelete(class_driver_task_hdl);
    vTaskDelete(host_lib_task_hdl);

    // Delete interrupt and queue
    gpio_isr_handler_remove(static_cast<gpio_num_t>(APP_QUIT_PIN));
    xQueueReset(app_event_queue);
    vQueueDelete(app_event_queue);
    ESP_LOGI(TAG, "End of the example");
}

extern "C" void usb_host_app_start(void)
{
    ESP_LOGI(TAG, "USB host library example");

    // Init BOOT button: Pressing the button simulates app request to exit
    // It will uninstall the class driver and USB Host Lib
    gpio_config_t input_pin = {};
    input_pin.pin_bit_mask = BIT64(APP_QUIT_PIN);
    input_pin.mode = GPIO_MODE_INPUT;
    input_pin.pull_up_en = GPIO_PULLUP_ENABLE;
    input_pin.intr_type = GPIO_INTR_NEGEDGE;

    ESP_ERROR_CHECK(gpio_config(&input_pin));
    ESP_ERROR_CHECK(gpio_install_isr_service(ESP_INTR_FLAG_LEVEL1));
    ESP_ERROR_CHECK(gpio_isr_handler_add(static_cast<gpio_num_t>(APP_QUIT_PIN), gpio_cb, nullptr));

    app_event_queue = xQueueCreate(10, sizeof(app_event_queue_t));
    app_event_queue_t evt_queue{};

    TaskHandle_t host_lib_task_hdl = nullptr;
    TaskHandle_t class_driver_task_hdl = nullptr;

    // Create usb host lib task
    BaseType_t task_created;
    task_created = xTaskCreatePinnedToCore(usb_host_lib_task,
                                           "usb_host",
                                           4096,
                                           xTaskGetCurrentTaskHandle(),
                                           HOST_LIB_TASK_PRIORITY,
                                           &host_lib_task_hdl,
                                           0);
    assert(task_created == pdTRUE);

    // Wait until the USB host library is installed
    ulTaskNotifyTake(pdFALSE, 1000);

    // Create class driver task
    task_created = xTaskCreatePinnedToCore(class_driver_task,
                                           "class",
                                           5 * 1024,
                                           nullptr,
                                           CLASS_TASK_PRIORITY,
                                           &class_driver_task_hdl,
                                           0);
    assert(task_created == pdTRUE);

    // Register example callback for the F710 gamepad so stick
    // movements are logged automatically when reports arrive.
    F710.attach(f710_example_callback);

    // Add a short delay to let the tasks run
    vTaskDelay(10);

    wait_for_quit_event(evt_queue);

    shutdown_usb_host_app(class_driver_task_hdl, host_lib_task_hdl);
}
