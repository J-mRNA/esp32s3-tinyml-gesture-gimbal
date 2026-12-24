/*
 * Host unit + simulated-reboot test for real main/camera/camera_service.c.
 * Compile:
 *   gcc -std=c11 -Wall -Wextra -Werror -Itests/host/camera_service_stubs \
 *     -I../<cross_stub_for_esp_err> -Imain/camera tests/host/test_camera_service.c \
 *     main/camera/camera_service.c main/camera/camera_config.c -o cam_service_test.exe
 * (On Windows the cross stub dir can point to AI STM32/test/tests/host/cam_link_stubs.)
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "camera_service.h"
#include "esp_camera.h"
#include "nvs.h"
#include "nvs_flash.h"

static sensor_t s_sensor;
static uint8_t s_blob[256];
static size_t s_blob_len;
static int s_has_blob;
static int s_blob_writes;
static int s_aec_value_calls;
static int s_agc_value_calls;
static int s_brightness_calls;
static const int k_sim_vts_max = 900;  /* fake OV3660 VTS clamp */

esp_err_t nvs_flash_init(void) { return ESP_OK; }
esp_err_t nvs_flash_erase(void) { s_has_blob = 0; return ESP_OK; }
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out)
{ (void)name; (void)mode; *out = 1; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    (void)h;
    if (!s_has_blob) return ESP_ERR_NOT_FOUND;
    if (*len < s_blob_len) return ESP_FAIL;
    if (strcmp(key, "user_cfg") != 0) return ESP_ERR_NOT_FOUND;
    memcpy(out, s_blob, s_blob_len);
    *len = s_blob_len;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t len)
{
    (void)h;
    assert(strcmp(key, "user_cfg") == 0 && len <= sizeof(s_blob));
    memcpy(s_blob, value, len);
    s_blob_len = len;
    s_has_blob = 1;
    s_blob_writes++;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }

#define DEF_SETTER_INT(name, status_field) \
static int name(sensor_t *s, int v) { s->status.status_field = v; return 0; }

static int set_brightness(sensor_t *s, int v) { s_brightness_calls++; s->status.brightness = v; return 0; }
DEF_SETTER_INT(set_contrast, contrast)
DEF_SETTER_INT(set_saturation, saturation)
DEF_SETTER_INT(set_ae_level, ae_level)
static int set_aec_value(sensor_t *s, int v)
{
    s_aec_value_calls++;
    if (v > k_sim_vts_max) v = k_sim_vts_max;
    if (v < 0) v = 0;
    s->status.aec_value = (uint16_t)v;
    return 0;
}
static int set_agc_gain(sensor_t *s, int v)
{ s_agc_value_calls++; s->status.agc_gain = (uint8_t)v; return 0; }
DEF_SETTER_INT(set_wb_mode, wb_mode)
DEF_SETTER_INT(set_exposure_ctrl, aec)
DEF_SETTER_INT(set_gain_ctrl, agc)
DEF_SETTER_INT(set_whitebal, awb)
DEF_SETTER_INT(set_hmirror, hmirror)
DEF_SETTER_INT(set_vflip, vflip)

esp_err_t esp_camera_init(const camera_config_t *config)
{
    (void)config;
    memset(&s_sensor, 0, sizeof(s_sensor));
    s_sensor.id.PID = OV3660_PID;
    s_sensor.status.aec = 1;
    s_sensor.status.agc = 1;
    s_sensor.status.awb = 1;
    s_sensor.status.aec_value = 342;  /* simulated boot auto-exposure readback */
    s_sensor.status.agc_gain = 5;
    s_sensor.set_brightness = set_brightness;
    s_sensor.set_contrast = set_contrast;
    s_sensor.set_saturation = set_saturation;
    s_sensor.set_ae_level = set_ae_level;
    s_sensor.set_aec_value = set_aec_value;
    s_sensor.set_agc_gain = set_agc_gain;
    s_sensor.set_wb_mode = set_wb_mode;
    s_sensor.set_exposure_ctrl = set_exposure_ctrl;
    s_sensor.set_gain_ctrl = set_gain_ctrl;
    s_sensor.set_whitebal = set_whitebal;
    s_sensor.set_hmirror = set_hmirror;
    s_sensor.set_vflip = set_vflip;
    return ESP_OK;
}
esp_err_t esp_camera_deinit(void) { return ESP_OK; }
sensor_t *esp_camera_sensor_get(void) { return &s_sensor; }
camera_fb_t *esp_camera_fb_get(void) { return NULL; }
void esp_camera_fb_return(camera_fb_t *fb) { (void)fb; }

static void write_blob_file(const char *path)
{
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(&s_blob_len, sizeof(s_blob_len), 1, f) == 1);
    assert(fwrite(s_blob, 1, s_blob_len, f) == s_blob_len);
    fclose(f);
}

static void read_blob_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    assert(fread(&s_blob_len, sizeof(s_blob_len), 1, f) == 1);
    assert(s_blob_len <= sizeof(s_blob));
    assert(fread(s_blob, 1, s_blob_len, f) == s_blob_len);
    s_has_blob = 1;
    fclose(f);
}

static void check_default_values(const camera_params_t *c)
{
    assert(c->brightness == 1);
    assert(c->contrast == 0);
    assert(c->saturation == 0);
    assert(c->ae_level == -3);
    assert(c->wb_mode == 1);
    assert(c->exposure_ctrl == 1);
    assert(c->gain_ctrl == 1);
    assert(c->whitebal == 1);
    assert(c->hmirror == 0);
    assert(c->vflip == 1);
}

int main(int argc, char **argv)
{
    assert(argc >= 3);
    const char *mode = argv[1];
    const char *file = argv[2];

    if (strcmp(mode, "write-custom") == 0) {
        assert(camera_service_init() == ESP_OK);
        camera_params_t cur;
        bool dirty, custom, nvs_ok;
        camera_service_get_settings(&cur, &dirty, &custom, &nvs_ok);
        check_default_values(&cur);
        assert(nvs_ok && !dirty && !custom);
        assert(s_aec_value_calls == 0 && s_agc_value_calls == 0);

        /* Preview: no NVS write; second identical apply calls no setters. */
        camera_params_t p = cur;
        p.brightness = 2;
        const int writes0 = s_blob_writes;
        assert(camera_service_apply_settings(&p, false, NULL) == CAM_RESULT_OK);
        assert(s_blob_writes == writes0);
        camera_service_get_settings(&cur, &dirty, &custom, &nvs_ok);
        assert(cur.brightness == 2 && dirty && custom);
        const int b_calls = s_brightness_calls;
        assert(camera_service_apply_settings(&p, false, NULL) == CAM_RESULT_OK);
        assert(s_brightness_calls == b_calls);

        /* Invalid config rejected without touching sensor or NVS. */
        camera_params_t bad = p;
        bad.brightness = 99;
        assert(camera_service_apply_settings(&bad, true, NULL) == CAM_RESULT_INVALID_ARG);
        assert(s_blob_writes == writes0 && s_brightness_calls == b_calls);

        /* Manual exposure preview/commit: simulated VTS clamp 1200->900 is read back & saved. */
        p.exposure_ctrl = 0;
        p.aec_value = 1200;
        assert(camera_service_apply_settings(&p, true, NULL) == CAM_RESULT_OK);
        camera_service_get_settings(&cur, &dirty, &custom, &nvs_ok);
        assert(cur.exposure_ctrl == 0 && cur.aec_value == 900 && !dirty && custom);

        /* Save the custom profile to leave on "power loss" and verify in a fresh process. */
        assert(camera_service_restore_defaults(NULL) == CAM_RESULT_OK);  /* clean starting point */
        camera_params_t saved = {0};
        camera_service_get_settings(&saved, NULL, NULL, NULL);
        saved.brightness = -2;
        saved.contrast = 2;
        saved.saturation = 3;
        saved.ae_level = 1;
        saved.wb_mode = 2;
        saved.gain_ctrl = 0;
        saved.agc_gain = 12;
        assert(camera_service_apply_settings(&saved, true, NULL) == CAM_RESULT_OK);
        write_blob_file(file);
        printf("PHASE1 custom profile saved to fake NVS\n");
        return 0;
    }

    if (strcmp(mode, "verify-custom") == 0) {
        read_blob_file(file);
        assert(camera_service_init() == ESP_OK);
        camera_params_t cur;
        bool dirty, custom;
        camera_service_get_settings(&cur, &dirty, &custom, NULL);
        assert(!dirty && custom);  /* NVS profile auto-applied, not dirty preview */
        assert(cur.brightness == -2 && cur.contrast == 2 && cur.saturation == 3);
        assert(cur.wb_mode == 2 && cur.gain_ctrl == 0 && cur.agc_gain == 12);

        /* Restore defaults while manual gain was off -> auto gain re-enabled and persisted. */
        assert(camera_service_restore_defaults(NULL) == CAM_RESULT_OK);
        camera_service_get_settings(&cur, &dirty, &custom, NULL);
        check_default_values(&cur);
        assert(!dirty && !custom);
        write_blob_file(file);
        printf("PHASE2 verified NVS reboot load + restore default persisted\n");
        return 0;
    }

    if (strcmp(mode, "verify-default") == 0) {
        read_blob_file(file);
        assert(camera_service_init() == ESP_OK);
        camera_params_t cur;
        bool dirty, custom;
        camera_service_get_settings(&cur, &dirty, &custom, NULL);
        check_default_values(&cur);
        assert(!dirty && !custom);
        printf("PHASE3 restore-default profile survived second simulated reboot\n");
        return 0;
    }
    return 2;
}
