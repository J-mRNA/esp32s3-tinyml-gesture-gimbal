/**
 * @file camera_config.c
 * @brief camera_config.h 纯 C 实现（无 ESP-IDF / HAL 依赖，可在主机与两端编译）。
 */

#include "camera_config.h"

#include <stddef.h>

static void put_u16_le(uint8_t *dst, int16_t value)
{
    const uint16_t u = (uint16_t)value;
    dst[0] = (uint8_t)(u & 0xFFu);
    dst[1] = (uint8_t)((u >> 8) & 0xFFu);
}

static int16_t get_i16_le(const uint8_t *src)
{
    const uint16_t u = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
    return (int16_t)u;
}

static bool in_range(int16_t value, int16_t lo, int16_t hi)
{
    return (value >= lo) && (value <= hi);
}

static int16_t clamp_i16(int16_t value, int16_t lo, int16_t hi)
{
    if (value < lo) {
        return lo;
    }
    if (value > hi) {
        return hi;
    }
    return value;
}

static int16_t norm_bool(int16_t value)
{
    return (value != 0) ? 1 : 0;
}

bool camera_config_is_valid(const camera_params_t *cfg)
{
    if (cfg == NULL) {
        return false;
    }
    return in_range(cfg->brightness, -3, 3) &&
           in_range(cfg->contrast, -3, 3) &&
           in_range(cfg->saturation, -4, 4) &&
           in_range(cfg->ae_level, -5, 5) &&
           in_range(cfg->aec_value, 0, 1200) &&
           in_range(cfg->agc_gain, 0, 64) &&
           in_range(cfg->wb_mode, 0, 4) &&
           ((cfg->exposure_ctrl == 0) || (cfg->exposure_ctrl == 1)) &&
           ((cfg->gain_ctrl == 0) || (cfg->gain_ctrl == 1)) &&
           ((cfg->whitebal == 0) || (cfg->whitebal == 1)) &&
           ((cfg->hmirror == 0) || (cfg->hmirror == 1)) &&
           ((cfg->vflip == 0) || (cfg->vflip == 1));
}

void camera_config_clamp(camera_params_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->brightness = clamp_i16(cfg->brightness, -3, 3);
    cfg->contrast = clamp_i16(cfg->contrast, -3, 3);
    cfg->saturation = clamp_i16(cfg->saturation, -4, 4);
    cfg->ae_level = clamp_i16(cfg->ae_level, -5, 5);
    cfg->aec_value = clamp_i16(cfg->aec_value, 0, 1200);
    cfg->agc_gain = clamp_i16(cfg->agc_gain, 0, 64);
    cfg->wb_mode = clamp_i16(cfg->wb_mode, 0, 4);
    cfg->exposure_ctrl = norm_bool(cfg->exposure_ctrl);
    cfg->gain_ctrl = norm_bool(cfg->gain_ctrl);
    cfg->whitebal = norm_bool(cfg->whitebal);
    cfg->hmirror = norm_bool(cfg->hmirror);
    cfg->vflip = norm_bool(cfg->vflip);
}

bool camera_config_equal(const camera_params_t *a, const camera_params_t *b)
{
    if ((a == NULL) || (b == NULL)) {
        return (a == b);
    }
    return (a->brightness == b->brightness) &&
           (a->contrast == b->contrast) &&
           (a->saturation == b->saturation) &&
           (a->ae_level == b->ae_level) &&
           (a->aec_value == b->aec_value) &&
           (a->agc_gain == b->agc_gain) &&
           (a->wb_mode == b->wb_mode) &&
           (a->exposure_ctrl == b->exposure_ctrl) &&
           (a->gain_ctrl == b->gain_ctrl) &&
           (a->whitebal == b->whitebal) &&
           (a->hmirror == b->hmirror) &&
           (a->vflip == b->vflip);
}

void camera_config_pack(const camera_params_t *cfg,
                        uint8_t out[CAMERA_CONFIG_PAYLOAD_LEN])
{
    if ((cfg == NULL) || (out == NULL)) {
        return;
    }
    put_u16_le(&out[0], cfg->brightness);
    put_u16_le(&out[2], cfg->contrast);
    put_u16_le(&out[4], cfg->saturation);
    put_u16_le(&out[6], cfg->ae_level);
    put_u16_le(&out[8], cfg->aec_value);
    put_u16_le(&out[10], cfg->agc_gain);
    put_u16_le(&out[12], cfg->wb_mode);

    uint8_t flags = 0u;
    if (cfg->exposure_ctrl != 0) flags |= CAMERA_CFG_BOOL_EXPOSURE_CTRL;
    if (cfg->gain_ctrl != 0) flags |= CAMERA_CFG_BOOL_GAIN_CTRL;
    if (cfg->whitebal != 0) flags |= CAMERA_CFG_BOOL_WHITEBAL;
    if (cfg->hmirror != 0) flags |= CAMERA_CFG_BOOL_HMIRROR;
    if (cfg->vflip != 0) flags |= CAMERA_CFG_BOOL_VFLIP;
    out[14] = flags;
    out[15] = 0u;
}

bool camera_config_unpack(const uint8_t in[CAMERA_CONFIG_PAYLOAD_LEN],
                          camera_params_t *cfg)
{
    if ((in == NULL) || (cfg == NULL)) {
        return false;
    }
    cfg->brightness = get_i16_le(&in[0]);
    cfg->contrast = get_i16_le(&in[2]);
    cfg->saturation = get_i16_le(&in[4]);
    cfg->ae_level = get_i16_le(&in[6]);
    cfg->aec_value = get_i16_le(&in[8]);
    cfg->agc_gain = get_i16_le(&in[10]);
    cfg->wb_mode = get_i16_le(&in[12]);

    const uint8_t flags = in[14];
    cfg->exposure_ctrl = (flags & CAMERA_CFG_BOOL_EXPOSURE_CTRL) ? 1 : 0;
    cfg->gain_ctrl = (flags & CAMERA_CFG_BOOL_GAIN_CTRL) ? 1 : 0;
    cfg->whitebal = (flags & CAMERA_CFG_BOOL_WHITEBAL) ? 1 : 0;
    cfg->hmirror = (flags & CAMERA_CFG_BOOL_HMIRROR) ? 1 : 0;
    cfg->vflip = (flags & CAMERA_CFG_BOOL_VFLIP) ? 1 : 0;
    return camera_config_is_valid(cfg);
}
