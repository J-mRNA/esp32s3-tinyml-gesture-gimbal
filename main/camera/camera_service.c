/**
 * @file camera_service.c
 * @brief OV3660 采集服务：Freenove ESP32-S3 WROOM CAM 固定引脚 + QVGA RGB565。
 */

#include "camera_service.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "esp_camera.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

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

#define CAMERA_NVS_NAMESPACE "cam_cfg"
#define CAMERA_NVS_KEY_USER  "user_cfg"
#define CAMERA_NVS_MAGIC     0x43414D31u  /* "CAM1" */
#define CAMERA_NVS_VERSION   1u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    camera_params_t config;
} camera_nvs_record_t;

static camera_params_t s_default_cfg;
static camera_params_t s_current_cfg;
static camera_params_t s_saved_cfg;
static uint16_t s_config_revision = 1;
static bool s_settings_ready;
static bool s_nvs_ok;

typedef int (*sensor_setting_fn_t)(sensor_t *sensor, int value);

static void _apply_sensor_setting(sensor_t *sensor, sensor_setting_fn_t setter,
                                  int value, const char *name)
{
    int result;

    (void)name;  /* 在启用 ESP_LOG 的构建中用于打印失败项名称 */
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

static int16_t _clamp_i16(int value, int16_t lo, int16_t hi)
{
    if (value < lo) {
        return lo;
    }
    if (value > hi) {
        return hi;
    }
    return (int16_t)value;
}

static uint8_t _run_setter(sensor_t *sensor, sensor_setting_fn_t setter, int value,
                           const char *name)
{
    (void)name;
    if (setter == NULL) {
        return CAM_RESULT_APPLY_FAILED;
    }
    const int ret = setter(sensor, value);
    if (ret != 0) {
        ESP_LOGW(TAG, "%s(%d) failed: %d", name, value, ret);
        return CAM_RESULT_APPLY_FAILED;
    }
    return CAM_RESULT_OK;
}

/**
 * @brief 按依赖顺序把目标参数应用到 sensor；prev=NULL 表示全量基线初始化，
 *        否则只调用发生变化的 setter。自动模式开启时不写对应手动曝光/增益寄存器，
 *        让硬件 AEC/AGC 保持连续收敛。
 */
static uint8_t _apply_to_sensor(sensor_t *sensor, const camera_params_t *target,
                                const camera_params_t *prev)
{
    const bool full = (prev == NULL);
    uint8_t result = CAM_RESULT_OK;

    const bool exp_changed = full || (target->exposure_ctrl != prev->exposure_ctrl);
    if (exp_changed) {
        if (_run_setter(sensor, sensor->set_exposure_ctrl, target->exposure_ctrl,
                        "set_exposure_ctrl") != CAM_RESULT_OK) {
            result = CAM_RESULT_APPLY_FAILED;
        }
    }
    if (!target->exposure_ctrl &&
        (full || exp_changed || (target->aec_value != prev->aec_value))) {
        if (_run_setter(sensor, sensor->set_aec_value, target->aec_value,
                        "set_aec_value") != CAM_RESULT_OK) {
            result = CAM_RESULT_APPLY_FAILED;
        }
    }

    const bool gain_changed = full || (target->gain_ctrl != prev->gain_ctrl);
    if (gain_changed) {
        if (_run_setter(sensor, sensor->set_gain_ctrl, target->gain_ctrl,
                        "set_gain_ctrl") != CAM_RESULT_OK) {
            result = CAM_RESULT_APPLY_FAILED;
        }
    }
    if (!target->gain_ctrl &&
        (full || gain_changed || (target->agc_gain != prev->agc_gain))) {
        if (_run_setter(sensor, sensor->set_agc_gain, target->agc_gain,
                        "set_agc_gain") != CAM_RESULT_OK) {
            result = CAM_RESULT_APPLY_FAILED;
        }
    }

    if ((full || (target->whitebal != prev->whitebal)) &&
        _run_setter(sensor, sensor->set_whitebal, target->whitebal,
                    "set_whitebal") != CAM_RESULT_OK) {
        result = CAM_RESULT_APPLY_FAILED;
    }
    if ((full || (target->wb_mode != prev->wb_mode)) &&
        _run_setter(sensor, sensor->set_wb_mode, target->wb_mode,
                    "set_wb_mode") != CAM_RESULT_OK) {
        result = CAM_RESULT_APPLY_FAILED;
    }

    if ((full || (target->brightness != prev->brightness)) &&
        _run_setter(sensor, sensor->set_brightness, target->brightness,
                    "set_brightness") != CAM_RESULT_OK) {
        result = CAM_RESULT_APPLY_FAILED;
    }
    if ((full || (target->contrast != prev->contrast)) &&
        _run_setter(sensor, sensor->set_contrast, target->contrast,
                    "set_contrast") != CAM_RESULT_OK) {
        result = CAM_RESULT_APPLY_FAILED;
    }
    if ((full || (target->saturation != prev->saturation)) &&
        _run_setter(sensor, sensor->set_saturation, target->saturation,
                    "set_saturation") != CAM_RESULT_OK) {
        result = CAM_RESULT_APPLY_FAILED;
    }
    if ((full || (target->ae_level != prev->ae_level)) &&
        _run_setter(sensor, sensor->set_ae_level, target->ae_level,
                    "set_ae_level") != CAM_RESULT_OK) {
        result = CAM_RESULT_APPLY_FAILED;
    }

    if ((full || (target->hmirror != prev->hmirror)) &&
        _run_setter(sensor, sensor->set_hmirror, target->hmirror,
                    "set_hmirror") != CAM_RESULT_OK) {
        result = CAM_RESULT_APPLY_FAILED;
    }
    if ((full || (target->vflip != prev->vflip)) &&
        _run_setter(sensor, sensor->set_vflip, target->vflip,
                    "set_vflip") != CAM_RESULT_OK) {
        result = CAM_RESULT_APPLY_FAILED;
    }
    return result;
}

/** @brief 以请求目标为骨架，用驱动回读的 sensor->status 覆盖实际写入成功的参数。 */
static void _readback_config(sensor_t *sensor, const camera_params_t *requested,
                             camera_params_t *actual)
{
    *actual = *requested;
    const camera_status_t *st = &sensor->status;
    actual->brightness = st->brightness;
    actual->contrast = st->contrast;
    actual->saturation = st->saturation;
    actual->ae_level = st->ae_level;
    actual->wb_mode = (int16_t)st->wb_mode;
    actual->exposure_ctrl = st->aec ? 1 : 0;
    actual->gain_ctrl = st->agc ? 1 : 0;
    actual->whitebal = st->awb ? 1 : 0;
    actual->hmirror = st->hmirror ? 1 : 0;
    actual->vflip = st->vflip ? 1 : 0;
    if (!actual->exposure_ctrl) {
        actual->aec_value = _clamp_i16((int)st->aec_value, 0, 1200);
    }
    if (!actual->gain_ctrl) {
        actual->agc_gain = _clamp_i16(st->agc_gain, 0, 64);
    }
}

static bool _nvs_init_once(void)
{
    esp_err_t err = nvs_flash_init();
    if ((err == ESP_ERR_NVS_NO_FREE_PAGES) || (err == ESP_ERR_NVS_NEW_VERSION_FOUND)) {
        ESP_LOGW(TAG, "NVS needs erase: %s", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

static bool _nvs_load_user(camera_params_t *cfg)
{
    if (!s_nvs_ok) {
        return false;
    }
    nvs_handle_t handle;
    if (nvs_open(CAMERA_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;  /* 首次上电尚未保存用户配置是正常情况 */
    }
    camera_nvs_record_t rec;
    memset(&rec, 0, sizeof(rec));
    size_t len = sizeof(rec);
    const esp_err_t err = nvs_get_blob(handle, CAMERA_NVS_KEY_USER, &rec, &len);
    nvs_close(handle);
    if ((err != ESP_OK) || (len != sizeof(rec)) ||
        (rec.magic != CAMERA_NVS_MAGIC) || (rec.version != CAMERA_NVS_VERSION)) {
        return false;
    }
    if (!camera_config_is_valid(&rec.config)) {
        ESP_LOGW(TAG, "Ignoring out-of-range camera config in NVS");
        return false;
    }
    *cfg = rec.config;
    return true;
}

static bool _nvs_save_user(const camera_params_t *cfg)
{
    if (!s_nvs_ok) {
        return false;
    }
    camera_nvs_record_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.magic = CAMERA_NVS_MAGIC;
    rec.version = CAMERA_NVS_VERSION;
    rec.config = *cfg;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(CAMERA_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return false;
    }
    err = nvs_set_blob(handle, CAMERA_NVS_KEY_USER, &rec, sizeof(rec));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS save failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

static void _build_default_cfg(sensor_t *sensor)
{
    /* 当前固件原有 _configure_ov3660 的 6 项固定配置；其余开关取当前驱动状态，
     * 手动参数预置值取启动时回读并限制在合法范围，自动模式下不会覆写自动调节。 */
    camera_params_t def;
    memset(&def, 0, sizeof(def));
    def.brightness = 1;
    def.contrast = 0;
    def.saturation = 0;
    def.ae_level = -3;
    def.aec_value = _clamp_i16((int)sensor->status.aec_value, 0, 1200);
    def.agc_gain = _clamp_i16(sensor->status.agc_gain, 0, 64);
    def.wb_mode = 1;  /* Sunny 暖白平衡预设 */
    def.exposure_ctrl = sensor->status.aec ? 1 : 0;
    def.gain_ctrl = sensor->status.agc ? 1 : 0;
    def.whitebal = sensor->status.awb ? 1 : 0;
    def.hmirror = 0;
    def.vflip = 1;
    camera_config_clamp(&def);
    s_default_cfg = def;
}

static uint8_t _apply_and_track(const camera_params_t *target, bool persist)
{
    sensor_t *sensor = esp_camera_sensor_get();
    if (!s_settings_ready || (sensor == NULL)) {
        return CAM_RESULT_NOT_READY;
    }
    if (!camera_config_is_valid(target)) {
        return CAM_RESULT_INVALID_ARG;
    }

    const camera_params_t before = s_current_cfg;
    camera_params_t actual;
    const uint8_t apply_res = _apply_to_sensor(sensor, target, &s_current_cfg);
    _readback_config(sensor, target, &actual);
    s_current_cfg = actual;
    if (!camera_config_equal(&before, &actual)) {
        s_config_revision++;
    }
    if (apply_res != CAM_RESULT_OK) {
        return apply_res;
    }
    if (persist) {
        if (!_nvs_save_user(&actual)) {
            return CAM_RESULT_NVS_FAILED;
        }
        s_saved_cfg = actual;
    }
    return CAM_RESULT_OK;
}

void camera_service_get_settings(camera_params_t *current_out, bool *dirty_out,
                                 bool *custom_out, bool *nvs_ok_out)
{
    if (current_out != NULL) {
        *current_out = s_current_cfg;
    }
    if (dirty_out != NULL) {
        *dirty_out = s_settings_ready && !camera_config_equal(&s_current_cfg, &s_saved_cfg);
    }
    if (custom_out != NULL) {
        *custom_out = s_settings_ready && !camera_config_equal(&s_current_cfg, &s_default_cfg);
    }
    if (nvs_ok_out != NULL) {
        *nvs_ok_out = s_nvs_ok;
    }
}

uint16_t camera_service_get_config_revision(void)
{
    return s_config_revision;
}

uint8_t camera_service_apply_settings(const camera_params_t *cfg, bool persist,
                                      camera_params_t *actual_out)
{
    if (cfg == NULL) {
        return CAM_RESULT_INVALID_ARG;
    }
    const uint8_t res = _apply_and_track(cfg, persist);
    if (actual_out != NULL) {
        *actual_out = s_current_cfg;
    }
    return res;
}

uint8_t camera_service_restore_defaults(camera_params_t *actual_out)
{
    const uint8_t res = _apply_and_track(&s_default_cfg, true);
    if (actual_out != NULL) {
        *actual_out = s_current_cfg;
    }
    return res;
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
    camera_config_t config = {   /* esp32-camera 官方采集配置结构 */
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
    _build_default_cfg(sensor);
    s_settings_ready = true;
    (void)_apply_to_sensor(sensor, &s_default_cfg, NULL);
    _readback_config(sensor, &s_default_cfg, &s_current_cfg);
    s_saved_cfg = s_current_cfg;

    s_nvs_ok = _nvs_init_once();
    camera_params_t saved_user;
    if (s_nvs_ok && _nvs_load_user(&saved_user)) {
        const uint8_t load_res = _apply_and_track(&saved_user, false);
        if (load_res == CAM_RESULT_OK) {
            s_saved_cfg = s_current_cfg;
            ESP_LOGI(TAG, "Loaded camera user profile from NVS (custom=%d)",
                     camera_config_equal(&s_current_cfg, &s_default_cfg) ? 0 : 1);
        } else {
            ESP_LOGW(TAG, "Applying NVS camera profile failed: %u", load_res);
        }
    }
    ESP_LOGI(TAG,
             "Camera defaults snapshot: b=%d c=%d s=%d ael=%d aec=%d agc=%d wb=%d "
             "flags=%d%d%d%d%d nvs=%d",
             (int)s_default_cfg.brightness, (int)s_default_cfg.contrast,
             (int)s_default_cfg.saturation, (int)s_default_cfg.ae_level,
             (int)s_default_cfg.aec_value, (int)s_default_cfg.agc_gain,
             (int)s_default_cfg.wb_mode, (int)s_default_cfg.exposure_ctrl,
             (int)s_default_cfg.gain_ctrl, (int)s_default_cfg.whitebal,
             (int)s_default_cfg.hmirror, (int)s_default_cfg.vflip, s_nvs_ok ? 1 : 0);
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
