/**
 * @file main.c
 * @brief ESP32-S3 应用入口：初始化显示与摄像头，并把 OV3660 画面送到 TFT 预览。
 *
 * 本文件只做启动编排和主循环；显示驱动归 lv_port_disp，界面归 camera_ui，
 * OV3660 采集与帧缓冲归 camera_service。
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "camera_service.h"
#include "camera_ui.h"
#include "gesture_service.h"
#include "lv_port_disp.h"
#include "lvgl/lvgl.h"

#define APP_LVGL_TICK_PERIOD_US   1000u
#define APP_MAIN_LOOP_DELAY_MS    10u
#define APP_FRAME_ERROR_DELAY_MS  100u
#define APP_FRAME_LOG_PERIOD_US   5000000u
#define APP_GESTURE_CLASSIFY_EVERY 2u

static const char *TAG = "app";
static esp_timer_handle_t s_lvgl_tick;

static void _log_memory(const char *stage)
{
    ESP_LOGI(TAG,
             "%s: internal free=%u B, largest=%u B; PSRAM free=%u B",
             stage,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

/** @brief LVGL 1 ms 时基的定时器回调，由 esp_timer 任务调用。 */
static void _lvgl_tick_callback(void *arg)
{
    (void)arg;
    lv_tick_inc(1);
}

static esp_err_t _lvgl_tick_start(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = _lvgl_tick_callback,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "lvgl_tick",
    };
    esp_err_t err = esp_timer_create(&timer_args, &s_lvgl_tick);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LVGL tick timer create failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_timer_start_periodic(s_lvgl_tick, APP_LVGL_TICK_PERIOD_US);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LVGL tick timer start failed: %s", esp_err_to_name(err));
        esp_timer_delete(s_lvgl_tick);
        s_lvgl_tick = NULL;
        return err;
    }

    return ESP_OK;
}

static esp_err_t _app_ui_init(camera_ui_t **ui_out)
{
    camera_ui_t *camera_ui;
    esp_err_t err;

    if (ui_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    err = _lvgl_tick_start();
    if (err != ESP_OK) {
        return err;
    }

    lv_init();

    err = lv_port_disp_init();
    if (err != ESP_OK) {
        return err;
    }

    camera_ui = camera_ui_create(lv_scr_act());
    if (camera_ui == NULL) {
        ESP_LOGE(TAG, "Camera preview UI creation failed");
        return ESP_ERR_NO_MEM;
    }

    if (!camera_ui_set_state(camera_ui, CAMERA_UI_STATE_OFFLINE)) {
        ESP_LOGE(TAG, "Camera preview UI state initialization failed");
        return ESP_ERR_INVALID_STATE;
    }

    *ui_out = camera_ui;
    return ESP_OK;
}

static void _log_loop_rate(uint32_t frame_count, int64_t elapsed_us,
                           uint64_t acquire_us_total, uint64_t render_us_total,
                           uint64_t ai_us_total, uint64_t detect_us_total,
                           uint64_t classify_us_total, uint32_t classify_count)
{
    uint32_t fps_x10;
    uint32_t avg_classify_ms;

    if ((elapsed_us <= 0) || (frame_count == 0)) {
        return;
    }

    fps_x10 = (uint32_t)(((uint64_t)frame_count * 10000000ULL) / (uint64_t)elapsed_us);
    avg_classify_ms = (classify_count == 0)
                          ? 0
                          : (uint32_t)(classify_us_total / (uint64_t)classify_count / 1000ULL);
    ESP_LOGI(TAG,
             "Gesture loop: %lu frames in %lld ms (%lu.%lu fps, wait %lu ms, detect %lu ms, "
             "classify %lu ms/%lu frames, AI total %lu ms, render %lu ms)",
             (unsigned long)frame_count, (long long)(elapsed_us / 1000),
             (unsigned long)(fps_x10 / 10), (unsigned long)(fps_x10 % 10),
             (unsigned long)(acquire_us_total / (uint64_t)frame_count / 1000ULL),
             (unsigned long)(detect_us_total / (uint64_t)frame_count / 1000ULL),
             (unsigned long)avg_classify_ms, (unsigned long)classify_count,
             (unsigned long)(ai_us_total / (uint64_t)frame_count / 1000ULL),
             (unsigned long)(render_us_total / (uint64_t)frame_count / 1000ULL));
}

void app_main(void)
{
    camera_ui_t *camera_ui = NULL;
    camera_service_frame_t frame;
    esp_err_t camera_err;
    bool preview_ready = false;
    bool ai_ready = false;
    bool ai_first_inference_done = false;
    bool last_gesture_valid = false;
    bool last_hand_present = false;
    char last_gesture_name[GESTURE_SERVICE_NAME_MAX] = "no_hand";
    float last_gesture_score = 0.0f;
    uint32_t ai_frame_index = 0;
    uint32_t classify_count = 0;
    uint32_t frame_count = 0;
    uint64_t acquire_us_total = 0;
    uint64_t render_us_total = 0;
    uint64_t ai_us_total = 0;
    uint64_t detect_us_total = 0;
    uint64_t classify_us_total = 0;
    int64_t rate_window_start_us = esp_timer_get_time();

    ESP_ERROR_CHECK(_app_ui_init(&camera_ui));

    _log_memory("After display init / before camera");
    camera_err = camera_service_init();
    if (camera_err != ESP_OK) {
        ESP_LOGE(TAG, "OV3660 initialization failed: %s", esp_err_to_name(camera_err));
        if (!camera_ui_set_state(camera_ui, CAMERA_UI_STATE_ERROR)) {
            ESP_LOGE(TAG, "Unable to show camera error state");
        }
    } else {
        _log_memory("After camera init / before gesture_service");
        esp_err_t ai_err = gesture_service_init();
        if (ai_err == ESP_OK) {
            ai_ready = true;
            _log_memory("After gesture_service init");
        } else {
            ESP_LOGE(TAG, "Gesture service init failed: %s", esp_err_to_name(ai_err));
        }
    }

    while (true) {
        if (camera_err == ESP_OK) {
            int64_t acquire_start_us = esp_timer_get_time();
            esp_err_t err = camera_service_acquire(&frame);
            int64_t acquire_done_us = esp_timer_get_time();

            if (err == ESP_OK) {
                if (!preview_ready) {
                    if (!camera_ui_set_state(camera_ui, CAMERA_UI_STATE_READY)) {
                        ESP_LOGE(TAG, "Unable to show camera ready state");
                    }
                    ESP_LOGI(TAG, "First camera frame received: %ux%u RGB565",
                             (unsigned)frame.width, (unsigned)frame.height);
                    preview_ready = true;
                }

                if (!camera_ui_set_preview_frame(camera_ui, frame.pixels,
                                                 frame.width, frame.height)) {
                    ESP_LOGW(TAG, "Unable to submit camera frame to preview UI");
                }

                if (ai_ready) {
                    gesture_service_result_t ai_result;
                    camera_ui_gesture_result_t ui_gesture;
                    const bool classify_now =
                        ((ai_frame_index % APP_GESTURE_CLASSIFY_EVERY) == 0u) ||
                        !last_gesture_valid;
                    const int64_t ai_start_us = esp_timer_get_time();
                    esp_err_t ai_err = gesture_service_process(frame.pixels, frame.width,
                                                               frame.height, classify_now,
                                                               &ai_result);
                    const int64_t ai_done_us = esp_timer_get_time();

                    if (ai_err == ESP_OK) {
                        if (ai_result.hand_found) {
                            if (ai_result.classified) {
                                strncpy(last_gesture_name, ai_result.gesture_name,
                                        sizeof(last_gesture_name) - 1u);
                                last_gesture_name[sizeof(last_gesture_name) - 1u] = '\0';
                                last_gesture_score = ai_result.score;
                                last_gesture_valid = true;
                                classify_count++;
                                ESP_LOGI(TAG,
                                         "Gesture: %s (%u%%), box=(%d,%d %dx%d), hand=%.2f, dets=%u, "
                                         "detect=%lu ms, classify=%lu ms, verifier=%.2f%s (%lu ms)",
                                         last_gesture_name,
                                         (unsigned)(last_gesture_score * 100.0f + 0.5f),
                                         (int)ai_result.box_x, (int)ai_result.box_y,
                                         (int)ai_result.box_w, (int)ai_result.box_h,
                                         ai_result.hand_score,
                                         (unsigned)ai_result.detection_count,
                                         (unsigned long)ai_result.detect_us / 1000UL,
                                         (unsigned long)ai_result.classify_us / 1000UL,
                                         ai_result.verifier_one_score,
                                         ai_result.verifier_used ? " USED" : "",
                                         (unsigned long)ai_result.verifier_us / 1000UL);
                            }
                            if (!last_hand_present) {
                                ESP_LOGI(TAG, "Hand detected: box=(%d,%d %dx%d), score=%.2f, dets=%u",
                                         (int)ai_result.box_x, (int)ai_result.box_y,
                                         (int)ai_result.box_w, (int)ai_result.box_h,
                                         ai_result.hand_score,
                                         (unsigned)ai_result.detection_count);
                            }
                        } else {
                            if (last_hand_present) {
                                ESP_LOGI(TAG, "Hand lost");
                            }
                            last_gesture_valid = false;
                            last_gesture_score = 0.0f;
                            strncpy(last_gesture_name, "no_hand", sizeof(last_gesture_name) - 1u);
                            last_gesture_name[sizeof(last_gesture_name) - 1u] = '\0';
                        }
                        last_hand_present = ai_result.hand_found;

                        ui_gesture.hand_found = ai_result.hand_found;
                        ui_gesture.box_x = ai_result.box_x;
                        ui_gesture.box_y = ai_result.box_y;
                        ui_gesture.box_w = ai_result.box_w;
                        ui_gesture.box_h = ai_result.box_h;
                        ui_gesture.gesture_name =
                            ai_result.hand_found
                                ? (ai_result.classified ? ai_result.gesture_name
                                                        : last_gesture_name)
                                : "no_hand";
                        ui_gesture.score = ai_result.hand_found
                                               ? (ai_result.classified ? ai_result.score
                                                                       : last_gesture_score)
                                               : 0.0f;
                        if (!camera_ui_set_gesture_result(camera_ui, &ui_gesture)) {
                            ESP_LOGW(TAG, "Unable to update gesture UI");
                        }

                        ai_us_total += (uint64_t)(ai_done_us - ai_start_us);
                        detect_us_total += ai_result.detect_us;
                        if (ai_result.classified) {
                            classify_us_total += ai_result.classify_us;
                        }
                        if (!ai_first_inference_done) {
                            ai_first_inference_done = true;
                            ESP_LOGI(TAG,
                                     "First AI inference: hand=%d, detect=%lu ms, "
                                     "classify=%lu ms, total=%lu ms",
                                     ai_result.hand_found ? 1 : 0,
                                     (unsigned long)ai_result.detect_us / 1000UL,
                                     (unsigned long)ai_result.classify_us / 1000UL,
                                     (unsigned long)(ai_done_us - ai_start_us) / 1000UL);
                            _log_memory("After first AI inference");
                        }
                    } else {
                        ESP_LOGW(TAG, "Gesture inference failed: %s", esp_err_to_name(ai_err));
                    }
                    ai_frame_index++;
                }

                /* 同步刷新并通过 SPI 发完后，才把帧缓冲归还给摄像头 DMA。 */
                int64_t render_start_us = esp_timer_get_time();
                lv_task_handler();
                lv_refr_now(NULL);
                int64_t render_done_us = esp_timer_get_time();
                camera_service_release();

                acquire_us_total += (uint64_t)(acquire_done_us - acquire_start_us);
                render_us_total += (uint64_t)(render_done_us - render_start_us);
                frame_count++;
                int64_t elapsed_us = esp_timer_get_time() - rate_window_start_us;
                if (elapsed_us >= APP_FRAME_LOG_PERIOD_US) {
                    _log_loop_rate(frame_count, elapsed_us, acquire_us_total,
                                   render_us_total, ai_us_total, detect_us_total,
                                   classify_us_total, classify_count);
                    frame_count = 0;
                    acquire_us_total = 0;
                    render_us_total = 0;
                    ai_us_total = 0;
                    detect_us_total = 0;
                    classify_us_total = 0;
                    classify_count = 0;
                    rate_window_start_us = esp_timer_get_time();
                }
                continue;
            }

            if (preview_ready) {
                ESP_LOGW(TAG, "Camera frame acquisition failed: %s", esp_err_to_name(err));
                if (!camera_ui_set_state(camera_ui, CAMERA_UI_STATE_ERROR)) {
                    ESP_LOGE(TAG, "Unable to show camera error state");
                }
                preview_ready = false;
            }
            vTaskDelay(pdMS_TO_TICKS(APP_FRAME_ERROR_DELAY_MS));
        }

        lv_task_handler();
        vTaskDelay(pdMS_TO_TICKS(APP_MAIN_LOOP_DELAY_MS));
    }
}
