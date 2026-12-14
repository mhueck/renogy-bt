idf_component_register(
    SRCS "vb_frame.c" "vb_diag.c" "vb_adv.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES bt nvs_flash esp_timer esp_system log
)
