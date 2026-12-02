idf_component_register(SRCS "main.c" "ssd1306.c" "mpu6500.c" "robot_face.c" "face_link.c" "ble_link.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_driver_i2c esp_driver_gpio esp_driver_uart esp_timer esp_hw_support bt nvs_flash)
