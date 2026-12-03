set(LL_EMBED "")
if(CONFIG_LL_USE_TLS)
  if(CONFIG_LL_TLS_CA)
    list(APPEND LL_EMBED "certs/ca.pem")
  endif()
  if(CONFIG_LL_TLS_CLIENT_CERT)
    list(APPEND LL_EMBED "certs/client.pem" "certs/client.key")
  endif()
endif()
foreach(f ${LL_EMBED})
  if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/${f}")
    message(FATAL_ERROR "LunaLink demo: ${f} is missing. See README \"TLS\": certificates are never committed.")
  endif()
endforeach()

idf_component_register(
  SRCS "app_main.c" "demo_tags.c"
  INCLUDE_DIRS "."
  REQUIRES lunalink driver nvs_flash esp_wifi esp_netif esp_event esp_timer
  EMBED_TXTFILES ${LL_EMBED})
