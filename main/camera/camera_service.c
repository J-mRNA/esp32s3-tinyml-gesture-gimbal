/**
 * @file camera_service.c
 * @brief OV3660 采集服务：Freenove ESP32-S3 WROOM CAM 固定引脚 + QVGA RGB565。
 */

#include "camera_service.h"

#include <stdbool.h>
#include <stddef.h>

#include "esp_camera.h"
#include "esp_log.h"

/* Freenove FNK0085 官方 Cam Pin 表（CAM_* / CSI_*）。 */
#define CAMERA_SERVICE_PIN_PWDN   (-1)
#define CAMERA_SERVICE_PIN_RESET  (-1)
#define CAMERA_SERVICE_PIN_XCLK   15
#define CAMERA_SERVICE_PIN_SIOD   4
#define CAMERA_SERVICE_PIN_SIOC   5
#define CAMERA_SERVICE_PIN_VSYNC  6
#define CAMERA_SERVICE_PIN_HREF   7
#define CAMERA_SERVICE_PIN_PCLK   13
#define CAMERA_SERVICE_PIN_D0     11
#define CAMERA_SERVICE_PIN_D1     9
#define CAMERA_SERVICE_PIN_D2     8
#define CAMERA_SERVICE_PIN_D3     10
#define CAMERA_SERVICE_PIN_D4     12
#define CAMERA_SERVICE_PIN_D5     18
#define CAMERA_SERVICE_PIN_D6     17
#define CAMERA_SERVICE_PIN_D7     16

#define CAMERA_SERVICE_XCLK_HZ          20000000
#define CAMERA_SERVICE_FRAME_WIDTH_PX   320
#define CAMERA_SERVICE_FRAME_HEIGHT_PX  240
#define CAMERA_SERVICE_FRAME_BYTES      (CAMERA_SERVICE_FRAME_WIDTH_PX * CAMERA_SERVICE_FRAME_HEIGHT_PX * 2)

static const char *TAG = "camera_service";
static bool s_initialized;
static camera_fb_t *s_active_fb;

typedef int (*sensor_setting_fn_t)(sensor_t *sensor, int value);

static void _apply_sensor_setting(sensor_t *sensor, sensor_setting_fn_t setter,
                                  int value, const char *name)
{
    int result;

    if (setter == NULL) {
        return;
    }

    result = setter(sensor, value);
    if (result != 0) {
        ESP_LOGW(TAG, "%s(%d) failed: %d", name, value, result);
    }
}

static void _configure_ov3660(sensor_t *sensor)
{
    if (sensor->id.PID != OV3660_PID) {
        ESP_LOGW(TAG, "Sensor PID 0x%04x is not OV3660 (0x%04x); keeping driver defaults",
                 sensor->id.PID, OV3660_PID);
        return;
    }

    /* Freenove 板载 OV3660 的安装方向与默认曝光设置。 */
    /* 本板 OV3660 相对 Freenove 参考安装方向旋转了 180°，镜像与垂直翻转同时取反。 */
    _apply_sensor_setting(sensor, sensor->set_hmirror, 0, "hmirror");
    _apply_sensor_setting(sensor, sensor->set_vflip, 1, "vflip");
    _apply_sensor_setting(sensor, sensor->set_brightness, 1, "brightness");
    _apply_sensor_setting(sensor, sensor->set_saturation, 0, "saturation");
    _apply_sensor_setting(sensor, sensor->set_ae_level, -3, "ae_level");
    /* 通道顺序修正后仍略偏冷，用驱动内置的 Sunny 暖白平衡预设校正色温。 */
    _apply_sensor_setting(sensor, sensor->set_wb_mode, 1, "wb_mode");
}

/**
 * @brief 把 OV3660 当前配置输出的 BGR565 大端像素转换为 LVGL 的 RGB565 小端像素。
 *
 * esp32-camera 的 OV3660 set_pixformat(RGB565) 写入 FORMAT_CTRL00=0x61，
 * 其寄存器注释为 "RGB565 (BGR)"。先交换高/低字节得到 BGR565 数值，再交换红/蓝通道。
 */
static void _convert_bgr565_to_rgb565(uint16_t *pixels, size_t pixel_count)
{
    for (size_t index = 0; index < pixel_count; index++) {
        uint16_t raw = pixels[index];
        uint16_t bgr565 = (uint16_t)((raw >> 8) | (raw << 8));
        uint16_t red = bgr565 & 0x001F;
        uint16_t green = bgr565 & 0x07E0;
        uint16_t blue = bgr565 & 0xF800;

        pixels[index] = (uint16_t)((red << 11) | green | (blue >> 11));
    }
}

esp_err_t camera_service_init(void)
{
    camera_config_t config = {
        .pin_pwdn = CAMERA_SERVICE_PIN_PWDN,
        .pin_reset = CAMERA_SERVICE_PIN_RESET,
        .pin_xclk = CAMERA_SERVICE_PIN_XCLK,
        .pin_sccb_sda = CAMERA_SERVICE_PIN_SIOD,
        .pin_sccb_scl = CAMERA_SERVICE_PIN_SIOC,
        .pin_d7 = CAMERA_SERVICE_PIN_D7,
        .pin_d6 = CAMERA_SERVICE_PIN_D6,
        .pin_d5 = CAMERA_SERVICE_PIN_D5,
        .pin_d4 = CAMERA_SERVICE_PIN_D4,
        .pin_d3 = CAMERA_SERVICE_PIN_D3,
        .pin_d2 = CAMERA_SERVICE_PIN_D2,
        .pin_d1 = CAMERA_SERVICE_PIN_D1,
        .pin_d0 = CAMERA_SERVICE_PIN_D0,
        .pin_vsync = CAMERA_SERVICE_PIN_VSYNC,
        .pin_href = CAMERA_SERVICE_PIN_HREF,
        .pin_pclk = CAMERA_SERVICE_PIN_PCLK,
        .xclk_freq_hz = CAMERA_SERVICE_XCLK_HZ,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_RGB565,
        .frame_size = FRAMESIZE_QVGA,
        .jpeg_quality = 12,
        /* 两个 PSRAM 帧缓冲：推理/显示期间摄像头继续采集，下一次取帧无需再等整帧。 */
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
        .sccb_i2c_port = -1,
        .jpeg_buffer_size = 0,
    };
    sensor_t *sensor;
    esp_err_t err;

    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    err = esp_camera_init(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_camera_init failed: %s (0x%x)", esp_err_to_name(err), err);
        return err;
    }

    sensor = esp_camera_sensor_get();
    if (sensor == NULL) {
        ESP_LOGE(TAG, "Camera initialized without a sensor handle");
        esp_camera_deinit();
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "Camera PID=0x%04x, QVGA RGB565, XCLK=%d Hz, PSRAM frame buffer",
             sensor->id.PID, CAMERA_SERVICE_XCLK_HZ);
    _configure_ov3660(sensor);
    s_initialized = true;
    return ESP_OK;
}

esp_err_t camera_service_acquire(camera_service_frame_t *frame)
{
    camera_fb_t *fb;
    size_t expected_len = CAMERA_SERVICE_FRAME_BYTES;

    if (frame == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_active_fb != NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    fb = esp_camera_fb_get();
    if (fb == NULL) {
        ESP_LOGE(TAG, "Camera frame acquisition failed");
        return ESP_FAIL;
    }

    if ((fb->format != PIXFORMAT_RGB565) ||
        (fb->width != CAMERA_SERVICE_FRAME_WIDTH_PX) ||
        (fb->height != CAMERA_SERVICE_FRAME_HEIGHT_PX) ||
        (fb->len != expected_len)) {
        ESP_LOGE(TAG, "Unexpected frame: %zux%zu format=%d len=%zu (expected %zu)",
                 fb->width, fb->height, fb->format, fb->len, expected_len);
        esp_camera_fb_return(fb);
        return ESP_ERR_INVALID_RESPONSE;
    }

    _convert_bgr565_to_rgb565((uint16_t *)fb->buf, fb->width * fb->height);

    frame->pixels = (const uint16_t *)fb->buf;
    frame->width = (uint16_t)fb->width;
    frame->height = (uint16_t)fb->height;
    s_active_fb = fb;
    return ESP_OK;
}

void camera_service_release(void)
{
    if (s_active_fb == NULL) {
        return;
    }

    esp_camera_fb_return(s_active_fb);
    s_active_fb = NULL;
}
