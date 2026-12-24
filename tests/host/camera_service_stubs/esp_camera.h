#ifndef STUB_ESP_CAMERA_H
#define STUB_ESP_CAMERA_H
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define OV3660_PID 0x3660
#define PIXFORMAT_RGB565 0
#define FRAMESIZE_QVGA 4
#define CAMERA_FB_IN_PSRAM 0
#define CAMERA_GRAB_LATEST 0
#define LEDC_TIMER_0 0
#define LEDC_CHANNEL_0 0
typedef struct { int brightness, contrast, saturation, ae_level, aec, agc, awb, hmirror, vflip, wb_mode; uint16_t aec_value; uint8_t agc_gain; } camera_status_t;
typedef struct sensor_t {
    struct { uint16_t PID; } id;
    camera_status_t status;
    int (*set_brightness)(struct sensor_t *, int);
    int (*set_contrast)(struct sensor_t *, int);
    int (*set_saturation)(struct sensor_t *, int);
    int (*set_ae_level)(struct sensor_t *, int);
    int (*set_aec_value)(struct sensor_t *, int);
    int (*set_agc_gain)(struct sensor_t *, int);
    int (*set_wb_mode)(struct sensor_t *, int);
    int (*set_exposure_ctrl)(struct sensor_t *, int);
    int (*set_gain_ctrl)(struct sensor_t *, int);
    int (*set_whitebal)(struct sensor_t *, int);
    int (*set_hmirror)(struct sensor_t *, int);
    int (*set_vflip)(struct sensor_t *, int);
} sensor_t;
typedef struct { uint8_t *buf; size_t len; uint16_t width, height; int format; } camera_fb_t;
typedef struct {
    int pin_pwdn, pin_reset, pin_xclk, pin_sccb_sda, pin_sccb_scl;
    int pin_d7, pin_d6, pin_d5, pin_d4, pin_d3, pin_d2, pin_d1, pin_d0;
    int pin_vsync, pin_href, pin_pclk, xclk_freq_hz, ledc_timer, ledc_channel;
    int pixel_format, frame_size, jpeg_quality, fb_count, fb_location, grab_mode, sccb_i2c_port, jpeg_buffer_size;
} camera_config_t;
esp_err_t esp_camera_init(const camera_config_t *config);
esp_err_t esp_camera_deinit(void);
sensor_t *esp_camera_sensor_get(void);
camera_fb_t *esp_camera_fb_get(void);
void esp_camera_fb_return(camera_fb_t *fb);
#endif
