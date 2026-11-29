set(R "${CMAKE_CURRENT_LIST_DIR}/../..")
idf_component_register(
    SRCS "main.c" "radio_cfg.c" "status.c" "link.c" "player.c" "oled.c" "ui.c" "console.c"
         "${R}/main/ambe_codec.c" "${R}/main/wifi_net.c" "${R}/main/cfg_parse.c"
         "${R}/vradio/dstar.c" "${R}/dstar_pc/refl.c"
    INCLUDE_DIRS "." "${R}/main" "${R}/vradio" "${R}/dstar_pc"
    REQUIRES mbelib_neo driver esp_timer nvs_flash esp_wifi esp_netif esp_event lwip esp_system vfs
)
