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
#include "gesture_uart.h"
#include "lv_port_disp.h"
#include "lvgl/lvgl.h"

#define APP_LVGL_TICK_PERIOD_US   1000u
#define APP_MAIN_LOOP_DELAY_MS    10u
#define APP_FRAME_ERROR_DELAY_MS  100u
#define APP_FRAME_LOG_PERIOD_US   5000000u
#define APP_GESTURE_CLASSIFY_EVERY 2u
#define APP_CAM_STATE_PERIOD_MS   500u

static const char *TAG = "app";
static esp_timer_handle_t s_lvgl_tick;

static uint8_t _percent_from_unit(float value)
{
    int percent = (int)(value * 100.0f + 0.5f);
    if (percent < 0) {
        return 0;
    }
    if (percent > 100) {
        return 100;
    }
    return (uint8_t)percent;
}

static int16_t _offset_permille(uint16_t value, uint16_t target)
{
    if (target == 0) {
        return 0;
    }
    int32_t offset = ((int32_t)value - (int32_t)target) * 1000 / (int32_t)target;
    if (offset > 1000) {
        offset = 1000;
    } else if (offset < -1000) {
        offset = -1000;
    }
    return (int16_t)offset;
}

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

static void _fill_camera_state(gesture_uart_camera_state_t *state, uint8_t result_code,
                               bool ack_valid, uint8_t ack_cmd, uint8_t ack_seq)
{
    memset(state, 0, sizeof(*state));
    bool dirty = false;
    bool custom = false;
    bool nvs_ok = false;
    camera_service_get_settings(&state->config, &dirty, &custom, &nvs_ok);
    state->revision = camera_service_get_config_revision();
    state->result_code = result_code;
    state->ack_cmd = ack_valid ? ack_cmd : 0u;
    state->ack_seq = ack_valid ? ack_seq : 0u;
    if (nvs_ok) {
        state->state_flags |= CAM_STATE_FLAG_NVS_OK;
    }
    if (dirty) {
        state->state_flags |= CAM_STATE_FLAG_DIRTY;
    }
    if (custom) {
        state->state_flags |= CAM_STATE_FLAG_CUSTOM;
    }
    if (result_code != CAM_RESULT_OK) {
        state->state_flags |= CAM_STATE_FLAG_ERROR;
    }
    if (ack_valid) {
        state->state_flags |= CAM_STATE_FLAG_ACK_VALID;
    }
}

/** @brief 处理 STM32 下行摄像头参数请求，并周期广播当前配置（主循环顶部调用）。 */
static void _service_camera_link(bool uart_ready, bool camera_ready)
{
    static uint32_t last_broadcast_ms = 0;
    static bool have_last_exec = false;
    static uint8_t last_seq = 0;
    static uint8_t last_cmd = 0;
    static uint8_t last_result = CAM_RESULT_OK;
    static uint32_t last_exec_ms = 0;

    if (!uart_ready) {
        return;
    }

    gesture_uart_camera_cmd_t cmd;
    unsigned handled = 0;
    while ((handled < 8u) && gesture_uart_take_camera_cmd(&cmd)) {
        handled++;
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
        uint8_t result = CAM_RESULT_OK;

        const bool duplicate =
            have_last_exec && (last_seq == cmd.seq) && (last_cmd == cmd.cmd) &&
            ((now_ms - last_exec_ms) < 2000u);

        if (duplicate) {
            /* STM32 在应答丢失后重发同 seq/cmd：直接重发最近结果，不重复写 NVS。 */
            result = last_result;
        } else {
            if (cmd.cmd == CAM_CMD_GET) {
                result = camera_ready ? CAM_RESULT_OK : CAM_RESULT_NOT_READY;
            } else if (!camera_ready) {
                result = CAM_RESULT_NOT_READY;
            } else if (cmd.cmd == CAM_CMD_SET) {
                result = camera_service_apply_settings(&cmd.config, false, NULL);
            } else if (cmd.cmd == CAM_CMD_SAVE) {
                result = camera_service_apply_settings(&cmd.config, true, NULL);
            } else if (cmd.cmd == CAM_CMD_RESET_DEFAULT) {
                result = camera_service_restore_defaults(NULL);
            } else {
                result = CAM_RESULT_BAD_CMD;
            }
            have_last_exec = true;
            last_seq = cmd.seq;
            last_cmd = cmd.cmd;
            last_result = result;
            last_exec_ms = now_ms;
        }

        gesture_uart_camera_state_t state;
        _fill_camera_state(&state, result, true, cmd.cmd, cmd.seq);
        if (camera_ready) {
            state.state_flags |= CAM_STATE_FLAG_READY;
        } else {
            state.state_flags &= (uint8_t)~CAM_STATE_FLAG_READY;
        }
        if (gesture_uart_send_camera_state(&state) != ESP_OK) {
            ESP_LOGW(TAG, "Camera state TX failed (cmd=%u)", (unsigned)cmd.cmd);
        }
        if ((cmd.cmd != CAM_CMD_GET) || (result != CAM_RESULT_OK)) {
            ESP_LOGI(TAG,
                     "Camera cfg cmd=%u seq=%u%s result=%u flags=0x%02X rev=%u "
                     "b=%d c=%d s=%d ael=%d aec=%d agc=%d wb=%d exp/agc/wb=%d%d%d hm/vf=%d%d",
                     (unsigned)cmd.cmd, (unsigned)cmd.seq, duplicate ? " dup" : "",
                     (unsigned)result, (unsigned)state.state_flags,
                     (unsigned)state.revision, (int)state.config.brightness,
                     (int)state.config.contrast, (int)state.config.saturation,
                     (int)state.config.ae_level, (int)state.config.aec_value,
                     (int)state.config.agc_gain, (int)state.config.wb_mode,
                     (int)state.config.exposure_ctrl, (int)state.config.gain_ctrl,
                     (int)state.config.whitebal, (int)state.config.hmirror,
                     (int)state.config.vflip);
        }
    }

    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
    if ((now_ms - last_broadcast_ms) >= APP_CAM_STATE_PERIOD_MS) {
        last_broadcast_ms = now_ms;
        gesture_uart_camera_state_t state;
        _fill_camera_state(&state, camera_ready ? CAM_RESULT_OK : CAM_RESULT_NOT_READY,
                           false, 0, 0);
        if (camera_ready) {
            state.state_flags |= CAM_STATE_FLAG_READY;
        }
        (void)gesture_uart_send_camera_state(&state);
    }
}

void app_main(void)
{
    camera_ui_t *camera_ui = NULL;
    camera_service_frame_t frame;
    esp_err_t camera_err;
    bool preview_ready = false;
    bool ai_ready = false;
    bool uart_ready = false;
    bool uart_first_tx_logged = false;
    bool ai_first_inference_done = false;
    bool last_gesture_valid = false;
    bool last_hand_present = false;
    uint8_t last_hand_misses = 0;
    char last_gesture_name[GESTURE_SERVICE_NAME_MAX] = "no_hand";
    float last_gesture_score = 0.0f;
    int last_gesture_id = -1;
    bool last_gesture_verifier_used = false;
    uint32_t ai_frame_index = 0;
    uint32_t classify_count = 0;
    uint32_t frame_count = 0;
    uint64_t acquire_us_total = 0;
    uint64_t render_us_total = 0;
    uint64_t ai_us_total = 0;
    uint64_t detect_us_total = 0;
    uint64_t classify_us_total = 0;
    uint32_t uart_tx_count = 0;
    uint32_t uart_tx_errors = 0;
    uint32_t track_measured_frames = 0;
    uint32_t track_coast_frames = 0;
    uint32_t track_acquired_count = 0;
    uint32_t track_reacquired_count = 0;
    uint32_t track_lost_count = 0;
    uint32_t last_heartbeat_ms = 0;
    int64_t rate_window_start_us = esp_timer_get_time();

    ESP_ERROR_CHECK(_app_ui_init(&camera_ui));

    esp_err_t uart_err = gesture_uart_init();
    if (uart_err == ESP_OK) {
        uart_ready = true;
    } else {
        ESP_LOGE(TAG, "Gesture UART init failed: %s", esp_err_to_name(uart_err));
    }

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
        if (uart_ready) {
            if (gesture_uart_poll_rx()) {
                gesture_uart_link_status_t link_status;
                gesture_uart_get_link_status(&link_status);
                ESP_LOGI(TAG,
                         "UART RX: ack_seq=%u flags=0x%02X cmd=%u stm32_ms=%u rx_frames=%lu",
                         (unsigned)link_status.ack_seq, (unsigned)link_status.link_flags,
                         (unsigned)link_status.command, (unsigned)link_status.stm32_uptime_ms,
                         (unsigned long)link_status.rx_frames);
            }
        }
        _service_camera_link(uart_ready, camera_err == ESP_OK);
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
                    camera_ui_gesture_result_t ui_gesture = {0};
                    const bool classify_now =
                        ((ai_frame_index % APP_GESTURE_CLASSIFY_EVERY) == 0u) ||
                        !last_gesture_valid;
                    const int64_t ai_start_us = esp_timer_get_time();
                    esp_err_t ai_err = gesture_service_process(frame.pixels, frame.width,
                                                               frame.height, classify_now,
                                                               &ai_result);
                    const int64_t ai_done_us = esp_timer_get_time();

                    if (ai_err == ESP_OK) {
                        if (ai_result.hand_found && ai_result.hand_measured) {
                            track_measured_frames++;
                        } else if (ai_result.hand_found && ai_result.hand_coasting) {
                            track_coast_frames++;
                        }
                        if (ai_result.hand_acquired) {
                            track_acquired_count++;
                        }
                        if (ai_result.hand_reacquired) {
                            track_reacquired_count++;
                        }
                        if (ai_result.hand_lost) {
                            track_lost_count++;
                        }

                        if (ai_result.hand_found) {
                            if (ai_result.classified) {
                                strncpy(last_gesture_name, ai_result.gesture_name,
                                        sizeof(last_gesture_name) - 1u);
                                last_gesture_name[sizeof(last_gesture_name) - 1u] = '\0';
                                last_gesture_score = ai_result.score;
                                last_gesture_id = ai_result.gesture_id;
                                last_gesture_verifier_used = ai_result.verifier_used;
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
                                ESP_LOGI(TAG,
                                         "Hand detected: box=(%d,%d %dx%d), score=%.2f, dets=%u",
                                         (int)ai_result.box_x, (int)ai_result.box_y,
                                         (int)ai_result.box_w, (int)ai_result.box_h,
                                         ai_result.hand_score,
                                         (unsigned)ai_result.detection_count);
                            } else if (ai_result.hand_reacquired) {
                                ESP_LOGI(TAG,
                                         "Hand reacquired: box=(%d,%d %dx%d), score=%.2f, "
                                         "after %u coast frames",
                                         (int)ai_result.box_x, (int)ai_result.box_y,
                                         (int)ai_result.box_w, (int)ai_result.box_h,
                                         ai_result.hand_score,
                                         (unsigned)last_hand_misses);
                            }
                            if (ai_result.coast_started) {
                                ESP_LOGI(TAG,
                                         "Hand coasting: hold box=(%d,%d %dx%d), score=%.2f, "
                                         "miss=%u (latest raw dets=%u)",
                                         (int)ai_result.box_x, (int)ai_result.box_y,
                                         (int)ai_result.box_w, (int)ai_result.box_h,
                                         ai_result.hand_score,
                                         (unsigned)ai_result.missed_frames,
                                         (unsigned)ai_result.detection_count);
                            }
                        } else {
                            if (last_hand_present) {
                                ESP_LOGI(TAG, "Hand lost (tracker coast expired)");
                            }
                            last_gesture_valid = false;
                            last_gesture_score = 0.0f;
                            last_gesture_id = -1;
                            last_gesture_verifier_used = false;
                            strncpy(last_gesture_name, "no_hand", sizeof(last_gesture_name) - 1u);
                            last_gesture_name[sizeof(last_gesture_name) - 1u] = '\0';
                        }
                        last_hand_present = ai_result.hand_found;
                        last_hand_misses = ai_result.missed_frames;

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
                        ui_gesture.hand_score =
                            ai_result.hand_found ? ai_result.hand_score : 0.0f;
                        if (!camera_ui_set_gesture_result(camera_ui, &ui_gesture)) {
                            ESP_LOGW(TAG, "Unable to update gesture UI");
                        }

                        if (uart_ready) {
                            gesture_uart_tracking_t tx = {0};
                            tx.frame_w = frame.width;
                            tx.frame_h = frame.height;
                            tx.target_x = (uint16_t)(frame.width / 2u);
                            tx.target_y = (uint16_t)(frame.height / 2u);
                            tx.timestamp_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
                            if (ai_result.hand_found) {
                                const uint16_t cx =
                                    (uint16_t)(ai_result.box_x + (ai_result.box_w / 2));
                                const uint16_t cy =
                                    (uint16_t)(ai_result.box_y + (ai_result.box_h / 2));
                                const int16_t offset_x = _offset_permille(cx, tx.target_x);
                                const int16_t offset_y = _offset_permille(cy, tx.target_y);
                                const bool measured =
                                    ai_result.hand_measured && !ai_result.hand_coasting;
                                const bool gesture_valid =
                                    measured && (last_gesture_id >= 0) && (last_gesture_id != 7) &&
                                    (last_gesture_id != 10) && (last_gesture_score >= 0.50f);
                                uint8_t flags = GESTURE_UART_FLAG_HAND_VALID;
                                if (ai_result.hand_coasting) {
                                    flags |= GESTURE_UART_FLAG_HAND_COASTING;
                                }
                                if (gesture_valid) {
                                    flags |= GESTURE_UART_FLAG_GESTURE_VALID;
                                }
                                if (measured && last_gesture_verifier_used) {
                                    flags |= GESTURE_UART_FLAG_VERIFIER_USED;
                                }
                                if ((offset_x >= -50) && (offset_x <= 50) &&
                                    (offset_y >= -50) && (offset_y <= 50)) {
                                    flags |= GESTURE_UART_FLAG_HAND_CENTERED;
                                }
                                tx.flags = flags;
                                tx.gesture_id =
                                    (last_gesture_id >= 0) ? (uint8_t)last_gesture_id : 0xFFu;
                                tx.gesture_confidence = _percent_from_unit(last_gesture_score);
                                tx.hand_score = _percent_from_unit(ai_result.hand_score);
                                tx.center_x = cx;
                                tx.center_y = cy;
                                tx.offset_x_permille = offset_x;
                                tx.offset_y_permille = offset_y;
                                tx.box_w = (uint16_t)ai_result.box_w;
                                tx.box_h = (uint16_t)ai_result.box_h;
                            } else {
                                tx.gesture_id = 0xFFu;
                            }

                            esp_err_t tx_err = gesture_uart_send_tracking(&tx);
                            if (tx_err == ESP_OK) {
                                uart_tx_count++;
                                if (ai_result.hand_coasting && ai_result.coast_started) {
                                    ESP_LOGI(TAG,
                                             "UART TX coast: flags=0x%02X center=(%u,%u) "
                                             "offset=(%d,%d)permille gesture_id=0x%02X",
                                             (unsigned)tx.flags, (unsigned)tx.center_x,
                                             (unsigned)tx.center_y,
                                             (int)tx.offset_x_permille,
                                             (int)tx.offset_y_permille,
                                             (unsigned)tx.gesture_id);
                                } else if (ai_result.hand_reacquired) {
                                    ESP_LOGI(TAG,
                                             "UART TX reacquired: flags=0x%02X center=(%u,%u) "
                                             "offset=(%d,%d)permille score=%u",
                                             (unsigned)tx.flags, (unsigned)tx.center_x,
                                             (unsigned)tx.center_y,
                                             (int)tx.offset_x_permille,
                                             (int)tx.offset_y_permille,
                                             (unsigned)tx.hand_score);
                                }
                                if (!uart_first_tx_logged) {
                                    ESP_LOGI(TAG,
                                             "UART TX tracking: flags=0x%02X center=(%u,%u) "
                                             "offset=(%d,%d)permille target=(%u,%u) "
                                             "gesture_id=0x%02X conf=%u hand=%u",
                                             (unsigned)tx.flags, (unsigned)tx.center_x,
                                             (unsigned)tx.center_y, (int)tx.offset_x_permille,
                                             (int)tx.offset_y_permille, (unsigned)tx.target_x,
                                             (unsigned)tx.target_y, (unsigned)tx.gesture_id,
                                             (unsigned)tx.gesture_confidence,
                                             (unsigned)tx.hand_score);
                                    uart_first_tx_logged = true;
                                }
                            } else {
                                uart_tx_errors++;
                                if (uart_tx_errors <= 4) {
                                    ESP_LOGW(TAG, "UART TX tracking failed: %s",
                                             esp_err_to_name(tx_err));
                                }
                            }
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
                    if (uart_ready) {
                        gesture_uart_link_status_t link_status;
                        gesture_uart_get_link_status(&link_status);
                        ESP_LOGI(TAG,
                                 "UART link: tx=%lu tx_err=%lu rx=%lu crc_err=%lu "
                                 "format_err=%lu last_ack=%u",
                                 (unsigned long)uart_tx_count,
                                 (unsigned long)uart_tx_errors,
                                 (unsigned long)link_status.rx_frames,
                                 (unsigned long)link_status.crc_errors,
                                 (unsigned long)link_status.format_errors,
                                 (unsigned)link_status.ack_seq);
                    }
                    ESP_LOGI(TAG,
                             "Tracker: measured=%lu coast=%lu acquired=%lu "
                             "reacquired=%lu lost=%lu",
                             (unsigned long)track_measured_frames,
                             (unsigned long)track_coast_frames,
                             (unsigned long)track_acquired_count,
                             (unsigned long)track_reacquired_count,
                             (unsigned long)track_lost_count);
                    frame_count = 0;
                    acquire_us_total = 0;
                    render_us_total = 0;
                    ai_us_total = 0;
                    detect_us_total = 0;
                    classify_us_total = 0;
                    classify_count = 0;
                    track_measured_frames = 0;
                    track_coast_frames = 0;
                    track_acquired_count = 0;
                    track_reacquired_count = 0;
                    track_lost_count = 0;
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
            if (uart_ready) {
                const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
                if ((now_ms - last_heartbeat_ms) >= 500u) {
                    if (gesture_uart_send_heartbeat(now_ms) == ESP_OK) {
                        uart_tx_count++;
                    } else {
                        uart_tx_errors++;
                    }
                    last_heartbeat_ms = now_ms;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(APP_FRAME_ERROR_DELAY_MS));
        }

        lv_task_handler();
        vTaskDelay(pdMS_TO_TICKS(APP_MAIN_LOOP_DELAY_MS));
    }
}
