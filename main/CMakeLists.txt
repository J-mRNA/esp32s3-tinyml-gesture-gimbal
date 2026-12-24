idf_component_register(
    SRCS "main.c"
         "ui/camera_ui.c"
         "camera/camera_service.c"
         "gesture/gesture_service.cpp"
         "uart/gesture_uart.c"
    INCLUDE_DIRS "."
                 "ui"
                 "camera"
                 "gesture"
                 "uart"
    REQUIRES LVGL hand_gesture_recognition esp_driver_uart
    EMBED_FILES "gesture/one_verifier_cnn.espdl"
)
