idf_component_register(
    SRCS
        # Application core
        "main.cpp"
        "app/app.cpp"
        "app/app_clock.cpp"
        "app/app_data.cpp"
        "app/app_event.cpp"
        "app/app_idle.cpp"
        "board/battery.cpp"
        "board/board.cpp"

        # Display and input devices
        "devices/sticky_buttons.cpp"
        "devices/sticky_buzzer.cpp"
        "devices/sticky_display.cpp"
        "devices/sticky_mic.cpp"
        "devices/sticky_touch.cpp"

        # Network
        "net/net_client.cpp"
        "net/wifi.cpp"

        # Pages
        "pages/ai_voice_page.cpp"
        "pages/homebox_page.cpp"
        "pages/meal_plan_page.cpp"
        "pages/page.cpp"
        "pages/recipe_page.cpp"
        "pages/shopping_list_page.cpp"

        # Shared UI
        "ui/canvas.cpp"
        "ui/font.cpp"
    INCLUDE_DIRS "." "app" "board" "devices" "net" "pages" "ui"
    REQUIRES
        button
        debug_logging
        gt911
        seeed_epaper
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_i2s
        esp_driver_ledc
        esp_driver_spi
        esp_event
        esp_http_client
        esp_netif
        esp_timer
        esp_wifi
        nvs_flash
)