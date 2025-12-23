idf_component_register(SRCS "usb_host_lib_main.cpp" "class_driver.cpp" "f710_gamepad.cpp"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES usb esp_driver_gpio
                    )
