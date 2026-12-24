idf_component_register(SRCS "main.c" INCLUDE_DIRS "." REQUIRES lwip driver esp_wifi esp_event esp_netif esp_http_server esp_http_client nvs_flash EMBED_FILES "startup.pcm" "max_intro.pcm")
