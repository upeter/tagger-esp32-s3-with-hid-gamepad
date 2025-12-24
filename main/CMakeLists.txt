idf_component_register(SRCS "main.cpp" "usb_host_app.cpp" "class_driver.cpp" "f710_gamepad.cpp"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES usb esp_driver_gpio
                    )
