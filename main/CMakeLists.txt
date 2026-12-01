idf_component_register(
  SRCS "app_main.c" "demo_tags.c"
  INCLUDE_DIRS "."
  REQUIRES lunalink driver nvs_flash esp_wifi esp_netif esp_event esp_timer)
