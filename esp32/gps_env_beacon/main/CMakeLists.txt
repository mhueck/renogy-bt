idf_component_register(
    SRCS "app_main.c" "gps.c" "nmea.c" "env.c" "bme680.c" "bme680_calc.c" "gps_env_frame.c"
    INCLUDE_DIRS "."
    REQUIRES van_beacon esp_driver_i2c
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_timer esp_system log
)
