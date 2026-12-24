idf_component_register(
    SRCS "main.c"
         "ui/camera_ui.c"
         "camera/camera_service.c"
         "gesture/gesture_service.cpp"
    INCLUDE_DIRS "."
                 "ui"
                 "camera"
                 "gesture"
    REQUIRES LVGL hand_gesture_recognition
    EMBED_FILES "gesture/one_verifier_cnn.espdl"
)
