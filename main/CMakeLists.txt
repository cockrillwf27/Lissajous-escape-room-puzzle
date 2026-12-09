set(srcs
    "main.c" "game.c" "display.c" "gfx.c" "font5x7.c" "encoders.c"
    "wifi_portal.c" "nvs_store.c" "mqtt_app.c" "settings.c")

# AWS IoT certificates live in main/certs/ and are not committed to git.
# Without all three files the project still builds; MQTT is simply disabled.
set(cert_files certs/AmazonRootCA1.pem certs/device.cert.pem certs/device.private.key)
set(have_certs TRUE)
foreach(f ${cert_files})
    if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${f})
        set(have_certs FALSE)
    endif()
endforeach()
if(have_certs)
    set(embed ${cert_files})
else()
    set(embed "")
    message(WARNING "main/certs is missing a certificate or key: building with MQTT disabled")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "."
                       REQUIRES driver esp_driver_spi esp_driver_gpio esp_driver_i2c esp_lcd
                                esp_wifi esp_netif esp_event esp_timer nvs_flash esp_http_server
                       EMBED_TXTFILES ${embed})

if(have_certs)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HAVE_AWS_CERTS=1)
endif()
