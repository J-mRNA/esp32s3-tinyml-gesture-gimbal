/**
 * @file camera_service.h
 * @brief OV3660 摄像头服务：初始化、阻塞取帧和归还帧。
 *
 * 依赖：Espressif esp32-camera。调用上下文：同一任务顺序调用 acquire / release，
 * 不支持多任务并发取帧。输出的画面已经转换为 LVGL 16 位 RGB565 的本机字节序。
 */

#ifndef CAMERA_SERVICE_H
#define CAMERA_SERVICE_H

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 一帧只读画面。pixels 在 camera_service_release() 前有效，camera_ui 不复制它。 */
typedef struct {
    const uint16_t *pixels;
    uint16_t width;
    uint16_t height;
} camera_service_frame_t;

/**
 * @brief 按本板的固定 CAM_* 引脚初始化 OV3660，输出 QVGA RGB565 到 PSRAM。
 * @return ESP_OK 成功；否则返回 esp_camera_init 或 esp_camera_fb_get 的错误码。
 * @note 只能调用一次；依赖 PSRAM 已启用并已初始化完成。
 */
esp_err_t camera_service_init(void);

/**
 * @brief 阻塞取得最新一帧，并把字节序转换为 LVGL 可用的 RGB565。
 * @param frame 输出画面；pixels 在 release 前有效。
 * @return ESP_OK 成功；参数错误、未初始化或取帧失败返回对应错误码。
 * @note 同一时刻只允许一帧未归还。
 */
esp_err_t camera_service_acquire(camera_service_frame_t *frame);

/**
 * @brief 把当前帧归还给摄像头驱动，之后会重新开始 DMA 采集。
 * @note 必须在 ESP_OK 的 camera_service_acquire() 之后调用；重复调用为空操作。
 */
void camera_service_release(void);

#ifdef __cplusplus
}
#endif

#endif /* CAMERA_SERVICE_H */
