/**
 * @file hand_tracker.h
 * @brief 轻量手部轨迹管理层：双门限起轨、位置关联、短时保持（COAST）。
 *
 * 输入是同一帧经过低阈值手部检测器得到的候选框；输出是适合云台使用的
 * 稳定位置。本模块不访问摄像头、模型、LVGL 或 UART，可以在 PC 上单独测试。
 *
 * 状态机：
 *   SEARCH ──候选分数不足/不连续──> SEARCH
 *   SEARCH ──中分候选先记 pending────> ACQUIRING ──下一帧一致──> TRACKING
 *   SEARCH ──高分手部一帧────────────> TRACKING
 *   TRACKING ──本帧无匹配────────────> COASTING（保持上一帧框）
 *   COASTING ──匹配到新测量──────────> TRACKING
 *   COASTING ──连续漏检超过上限──────> SEARCH（本帧报告 lost）
 */
#ifndef HAND_TRACKER_H
#define HAND_TRACKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAND_TRACKER_MAX_DETECTIONS       10u

/* 检测器原始输出阈值：必须低于续轨阈值，才能在分数短暂回落时仍看到候选。 */
#define HAND_TRACKER_RAW_SCORE_MIN        0.15f
/* 新起轨：一帧达到 FAST_SCORE 直接锁定；否则需连续两帧达到 ACQUIRE_SCORE。 */
#define HAND_TRACKER_ACQUIRE_FAST_SCORE   0.45f
#define HAND_TRACKER_ACQUIRE_SCORE        0.22f
/* 已锁定后的续轨门限：低分但和上一框位置、大小相容的候选仍可续上。 */
#define HAND_TRACKER_KEEP_SCORE           0.15f
/* 位置/大小关联门限：中心距离 <= 0.85 * max(宽,高) + 24 px；宽高比 0.4..2.5。 */
#define HAND_TRACKER_GATE_SIZE_FACTOR     0.85f
#define HAND_TRACKER_GATE_MIN_PX          24.0f
#define HAND_TRACKER_SIZE_RATIO_MIN       0.40f
#define HAND_TRACKER_SIZE_RATIO_MAX       2.50f
/* 连续漏检最多保持的帧数（5 Hz 左右时约 0.37 s；再下一帧才判 lost）。 */
#define HAND_TRACKER_COAST_MAX_FRAMES     2u

typedef struct {
    float score;
    int16_t box_x;
    int16_t box_y;
    int16_t box_w;
    int16_t box_h;
} hand_tracker_detection_t;

typedef enum {
    HAND_TRACKER_STATE_SEARCH = 0,
    HAND_TRACKER_STATE_ACQUIRING,
    HAND_TRACKER_STATE_TRACKING,
    HAND_TRACKER_STATE_COASTING,
} hand_tracker_state_t;

typedef struct {
    hand_tracker_state_t state;
    bool hand_found;       /**< TRACKING 或 COASTING：输出框可用于跟踪。 */
    bool measured;         /**< 本帧有新的关联检测框（不是保持值）。 */
    bool coasting;         /**< 本帧框是最后一次实测框的短时保持。 */
    bool acquired;         /**< 本次更新完成新锁定（进入 TRACKING）。 */
    bool reacquired;       /**< 本次更新由 COASTING 重新匹配到实测。 */
    bool coast_started;    /**< 本次更新是锁定后的第一次漏检。 */
    bool lost;             /**< 本次更新超过最大保持帧数，正式失锁。 */
    uint8_t misses;        /**< 当前连续未匹配帧数；TRACKING 为 0。 */
    int16_t box_x;
    int16_t box_y;
    int16_t box_w;
    int16_t box_h;
    float hand_score;      /**< 最后匹配到的检测分数；COASTING 时为最后实测值。 */
} hand_tracker_output_t;

typedef struct {
    hand_tracker_state_t state;
    bool pending_valid;
    hand_tracker_detection_t pending;
    int16_t box_x;
    int16_t box_y;
    int16_t box_w;
    int16_t box_h;
    float hand_score;
    uint8_t misses;
} hand_tracker_t;

/** 初始化/复位轨迹状态；跨模型重载或应用重启时可调用。 */
void hand_tracker_init(hand_tracker_t *tracker);

/**
 * @brief 用本帧候选更新轨迹。
 * @param tracker 轨迹上下文（调用方持有，零动态内存）。
 * @param detections 本帧检测候选，允许为 NULL（count 为 0）。
 * @param count 候选数，最多取前 HAND_TRACKER_MAX_DETECTIONS 个。
 * @param output 本帧轨迹结果；调用方无需预先清零。
 * @note 同一上下文每个视频帧必须调用一次，漏检帧必须传入 count=0 以推进 COAST。
 */
void hand_tracker_update(hand_tracker_t *tracker,
                         const hand_tracker_detection_t *detections,
                         size_t count, hand_tracker_output_t *output);

#ifdef __cplusplus
}
#endif

#endif /* HAND_TRACKER_H */
