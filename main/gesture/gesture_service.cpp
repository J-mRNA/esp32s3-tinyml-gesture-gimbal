/**
 * @file gesture_service.cpp
 * @brief 乐鑫 ESP-DL 官方手部检测 + 手势分类的最小封装。
 */

#include "gesture_service.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <list>
#include <new>
#include <vector>

#include "dl_image_define.hpp"
#include "dl_image_preprocessor.hpp"
#include "dl_model_base.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "hand_detect.hpp"
#include "hand_gesture_recognition.hpp"
#include "hand_tracker.h"

namespace {

constexpr char TAG[] = "gesture_service";
/* 调参开关：1 = 逐帧打印低阈值原始候选和轨迹状态；定版固件 0，仅保留事件/计数日志。 */
#define HAND_TRACKER_TRACE 0

HandDetect *s_detector = nullptr;
hand_gesture_recognition::MobileNetV2 *s_classifier = nullptr;
dl::Model *s_one_verifier = nullptr;
dl::image::ImagePreprocessor *s_one_verifier_pre = nullptr;
bool s_initialized = false;
hand_tracker_t s_tracker;

extern const uint8_t one_verifier_cnn_espdl[] asm("_binary_one_verifier_cnn_espdl_start");
constexpr float kOneVerifierThreshold = 0.50f;

#if HAND_TRACKER_TRACE
const char *_tracker_state_name(hand_tracker_state_t state)
{
    switch (state) {
    case HAND_TRACKER_STATE_SEARCH:
        return "SEARCH";
    case HAND_TRACKER_STATE_ACQUIRING:
        return "ACQ";
    case HAND_TRACKER_STATE_TRACKING:
        return "TRACK";
    case HAND_TRACKER_STATE_COASTING:
        return "COAST";
    default:
        return "?";
    }
}
#endif

hand_tracker_detection_t _to_tracker_detection(const dl::detect::result_t &detection,
                                               uint16_t width, uint16_t height)
{
    const int x1 = std::max(0, detection.box[0]);
    const int y1 = std::max(0, detection.box[1]);
    const int x2 = std::min(static_cast<int>(width) - 1, detection.box[2]);
    const int y2 = std::min(static_cast<int>(height) - 1, detection.box[3]);
    hand_tracker_detection_t out = {};

    out.score = detection.score;
    out.box_x = static_cast<int16_t>(x1);
    out.box_y = static_cast<int16_t>(y1);
    out.box_w = static_cast<int16_t>(std::max(1, x2 - x1 + 1));
    out.box_h = static_cast<int16_t>(std::max(1, y2 - y1 + 1));
    return out;
}

const char *const kGestureNames[] = {
    "one", "two", "three", "four", "five", "like",
    "ok", "no_gesture", "call", "dislike", "no_hand",
};

int gesture_id_from_name(const char *name)
{
    if (name == nullptr) {
        return -1;
    }
    for (size_t i = 0; i < (sizeof(kGestureNames) / sizeof(kGestureNames[0])); ++i) {
        if (std::strcmp(name, kGestureNames[i]) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void set_gesture_name(gesture_service_result_t *result, const char *name, float score)
{
    std::strncpy(result->gesture_name, name, GESTURE_SERVICE_NAME_MAX - 1);
    result->gesture_name[GESTURE_SERVICE_NAME_MAX - 1] = '\0';
    result->gesture_id = gesture_id_from_name(name);
    result->score = score;
}

bool is_valid_gesture_name(const char *name)
{
    return (name != nullptr) &&
           (std::strcmp(name, "no_hand") != 0) &&
           (std::strcmp(name, "no_gesture") != 0) &&
           (std::strcmp(name, "unknown") != 0);
}

float run_one_verifier(const dl::image::img_t &img, const dl::detect::result_t &detection)
{
    if ((s_one_verifier == nullptr) || (s_one_verifier_pre == nullptr)) {
        return -1.0f;
    }
    const std::vector<int> crop_area = {
        detection.box[0], detection.box[1], detection.box[2], detection.box[3],
    };
    s_one_verifier_pre->preprocess(img, crop_area);
    s_one_verifier->run();
    auto &outputs = s_one_verifier->get_outputs();
    if (outputs.empty() || (outputs.begin()->second == nullptr)) {
        return -1.0f;
    }
    dl::TensorBase *output = outputs.begin()->second;
    if ((output->dtype != dl::DATA_TYPE_INT8) || (output->data == nullptr)) {
        return -1.0f;
    }
    const int8_t *logits = static_cast<const int8_t *>(output->data);
    const float l0 = dl::dequantize<int8_t>(logits[0], DL_SCALE(output->exponent));
    const float l1 = dl::dequantize<int8_t>(logits[1], DL_SCALE(output->exponent));
    return 1.0f / (1.0f + std::exp(l0 - l1));
}

} // namespace

extern "C" esp_err_t gesture_service_init(void)
{
    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    s_detector = new (std::nothrow) HandDetect(HandDetect::ESPDET_PICO_224_224_HAND, true);
    s_classifier = new (std::nothrow) hand_gesture_recognition::MobileNetV2(
        "mobilenetv2_0_5_128_128_gesture.espdl", 11, std::numeric_limits<float>::lowest());
    s_one_verifier = new (std::nothrow) dl::Model(
        reinterpret_cast<const char *>(one_verifier_cnn_espdl), "one_verifier_cnn.espdl",
        fbs::MODEL_LOCATION_IN_FLASH_RODATA);
    if (s_one_verifier != nullptr) {
        s_one_verifier_pre = new (std::nothrow) dl::image::ImagePreprocessor(
            s_one_verifier, {123.675f, 116.28f, 103.53f}, {58.395f, 57.12f, 57.375f});
    }
    if ((s_detector == nullptr) || (s_classifier == nullptr) ||
        (s_one_verifier == nullptr) || (s_one_verifier_pre == nullptr)) {
        delete s_detector;
        delete s_classifier;
        delete s_one_verifier_pre;
        delete s_one_verifier;
        s_detector = nullptr;
        s_classifier = nullptr;
        s_one_verifier_pre = nullptr;
        s_one_verifier = nullptr;
        return ESP_ERR_NO_MEM;
    }

    /* 让官方 HandDetect 输出较弱的候选；是否起轨/续轨由本地轨迹状态机决定。 */
    s_detector->set_score_thr(HAND_TRACKER_RAW_SCORE_MIN, 0);
    hand_tracker_init(&s_tracker);
    s_initialized = true;
    ESP_LOGI(TAG,
             "ESP-DL gesture service created; tracker raw_thr=%.2f acquire=%.2f fast=%.2f keep=%.2f coast=%u frames",
             HAND_TRACKER_RAW_SCORE_MIN, HAND_TRACKER_ACQUIRE_SCORE,
             HAND_TRACKER_ACQUIRE_FAST_SCORE, HAND_TRACKER_KEEP_SCORE,
             (unsigned)HAND_TRACKER_COAST_MAX_FRAMES);
    return ESP_OK;
}

extern "C" esp_err_t gesture_service_process(const uint16_t *rgb565, uint16_t width, uint16_t height,
                                              bool classify, gesture_service_result_t *result)
{
    if (!s_initialized || (s_detector == nullptr) || (s_classifier == nullptr)) {
        return ESP_ERR_INVALID_STATE;
    }
    if ((rgb565 == nullptr) || (result == nullptr) || (width != 320) || (height != 240)) {
        return ESP_ERR_INVALID_ARG;
    }

    std::memset(result, 0, sizeof(*result));
    result->gesture_id = -1;
    std::strncpy(result->gesture_name, "no_hand", GESTURE_SERVICE_NAME_MAX - 1);

    dl::image::img_t img = {
        .data = const_cast<uint16_t *>(rgb565),
        .width = width,
        .height = height,
        .pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565LE,
    };

    const int64_t detect_start_us = esp_timer_get_time();
    std::list<dl::detect::result_t> &detections = s_detector->run(img);
    const int64_t detect_done_us = esp_timer_get_time();
    result->detect_us = static_cast<uint32_t>(detect_done_us - detect_start_us);

    /* 低阈值候选按分数从高到低整理；后续位置框由轨迹状态机独立决定。 */
    std::vector<dl::detect::result_t> candidates;
    candidates.reserve(detections.size());
    for (const auto &detection : detections) {
        candidates.push_back(detection);
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const dl::detect::result_t &a, const dl::detect::result_t &b) {
                  return a.score > b.score;
              });
    result->detection_count = static_cast<uint8_t>(std::min<size_t>(candidates.size(), 255));

    hand_tracker_detection_t tracker_detections[HAND_TRACKER_MAX_DETECTIONS] = {};
    const size_t tracker_count = std::min<size_t>(candidates.size(), HAND_TRACKER_MAX_DETECTIONS);
    for (size_t i = 0; i < tracker_count; ++i) {
        tracker_detections[i] = _to_tracker_detection(candidates[i], width, height);
    }
    hand_tracker_output_t tracked;
    hand_tracker_update(&s_tracker, tracker_detections, tracker_count, &tracked);

#if HAND_TRACKER_TRACE
    {
        char raw_text[160] = {0};
        size_t used = 0;
        const size_t log_count = std::min<size_t>(candidates.size(), 3);
        for (size_t i = 0; i < log_count; ++i) {
            const hand_tracker_detection_t &d = tracker_detections[i];
            const int written = std::snprintf(raw_text + used, sizeof(raw_text) - used,
                                              "%s%.2f@(%d,%d %dx%d)", (i == 0) ? "" : " ",
                                              d.score, d.box_x, d.box_y, d.box_w, d.box_h);
            if ((written <= 0) || ((size_t)written >= (sizeof(raw_text) - used))) {
                break;
            }
            used += (size_t)written;
        }
        ESP_LOGI(TAG,
                 "TRACK raw=%lu [%s] -> %s found=%d measured=%d coast=%d miss=%u "
                 "box=(%d,%d %dx%d) score=%.2f events=%s%s%s%s",
                 (unsigned long)candidates.size(), raw_text,
                 _tracker_state_name(tracked.state), tracked.hand_found ? 1 : 0,
                 tracked.measured ? 1 : 0, tracked.coasting ? 1 : 0,
                 (unsigned)tracked.misses, tracked.box_x, tracked.box_y,
                 tracked.box_w, tracked.box_h, tracked.hand_score,
                 tracked.acquired ? "A" : "", tracked.reacquired ? "R" : "",
                 tracked.coast_started ? "C" : "", tracked.lost ? "L" : "");
    }
#endif

    result->hand_found = tracked.hand_found;
    result->hand_measured = tracked.measured;
    result->hand_coasting = tracked.coasting;
    result->hand_acquired = tracked.acquired;
    result->hand_reacquired = tracked.reacquired;
    result->coast_started = tracked.coast_started;
    result->hand_lost = tracked.lost;
    result->missed_frames = tracked.misses;
    if (!tracked.hand_found) {
        return ESP_OK;
    }

    result->box_x = tracked.box_x;
    result->box_y = tracked.box_y;
    result->box_w = tracked.box_w;
    result->box_h = tracked.box_h;
    result->hand_score = tracked.hand_score;

    /* COAST 帧没有新的实测框，不执行手势分类，也不产生新的 GESTURE_VALID。 */
    if (!tracked.measured || !classify) {
        return ESP_OK;
    }

    const int64_t classify_start_us = esp_timer_get_time();
    result->classified = true;

    struct classified_candidate_t {
        dl::detect::result_t detection;
        dl::cls::result_t classification;
        bool available = false;
        bool valid = false;
    };
    classified_candidate_t fallback;
    classified_candidate_t best_valid;
    float best_valid_score = 0.0f;
    constexpr size_t kMaxClassifiedDetections = 3;
    constexpr float kMinValidGestureScore = 0.50f;

    /* 以轨迹状态机选中的位置框为主分类对象；只把其他原始候选当标签兜底。
     * 不管标签最终来自哪个候选，result 的位置框始终保留轨迹输出，绝不改选。 */
    dl::detect::result_t tracked_detection = {};
    tracked_detection.category = 0;
    tracked_detection.score = tracked.hand_score;
    tracked_detection.box = {
        tracked.box_x, tracked.box_y,
        tracked.box_x + tracked.box_w - 1,
        tracked.box_y + tracked.box_h - 1,
    };
    std::vector<dl::detect::result_t> classify_candidates;
    classify_candidates.reserve(kMaxClassifiedDetections);
    classify_candidates.push_back(tracked_detection);
    for (const auto &candidate : candidates) {
        if (classify_candidates.size() >= kMaxClassifiedDetections) {
            break;
        }
        const hand_tracker_detection_t clipped = _to_tracker_detection(candidate, width, height);
        if ((clipped.box_x == tracked.box_x) && (clipped.box_y == tracked.box_y) &&
            (clipped.box_w == tracked.box_w) && (clipped.box_h == tracked.box_h)) {
            continue;
        }
        classify_candidates.push_back(candidate);
    }

    for (size_t i = 0; (i < classify_candidates.size()) && (i < kMaxClassifiedDetections); ++i) {
        const dl::detect::result_t &candidate = classify_candidates[i];
        const std::vector<int> crop_area = {
            candidate.box[0], candidate.box[1], candidate.box[2], candidate.box[3],
        };
        std::vector<dl::cls::result_t> classifications = s_classifier->run_crop(img, crop_area);
        if (classifications.empty() || (classifications.front().cat_name == nullptr)) {
            continue;
        }

        if (i == 0) {
            ESP_LOGI(TAG, "Top3: %s %.3f | %s %.3f | %s %.3f",
                     classifications[0].cat_name ? classifications[0].cat_name : "?",
                     classifications[0].score,
                     (classifications.size() > 1 && classifications[1].cat_name)
                         ? classifications[1].cat_name
                         : "?",
                     (classifications.size() > 1) ? classifications[1].score : 0.0f,
                     (classifications.size() > 2 && classifications[2].cat_name)
                         ? classifications[2].cat_name
                         : "?",
                     (classifications.size() > 2) ? classifications[2].score : 0.0f);
        }

        classified_candidate_t top1;
        top1.detection = candidate;
        top1.classification = classifications.front();
        top1.available = true;
        top1.valid = is_valid_gesture_name(top1.classification.cat_name);
        if (i == 0) {
            fallback = top1;
        }

        for (const auto &classification : classifications) {
            if ((classification.cat_name == nullptr) ||
                !is_valid_gesture_name(classification.cat_name) ||
                (classification.score < kMinValidGestureScore)) {
                continue;
            }
            if (!best_valid.available || (classification.score > best_valid_score)) {
                best_valid.detection = candidate;
                best_valid.classification = classification;
                best_valid.available = true;
                best_valid.valid = true;
                best_valid_score = classification.score;
            }
        }
    }

    const int64_t classify_done_us = esp_timer_get_time();
    result->classify_us = static_cast<uint32_t>(classify_done_us - classify_start_us);

    const classified_candidate_t *chosen =
        best_valid.available ? &best_valid : (fallback.available ? &fallback : nullptr);
    const bool need_one_verifier =
        (chosen == nullptr) || !is_valid_gesture_name(chosen->classification.cat_name) ||
        (chosen->classification.score < kMinValidGestureScore);
    if (need_one_verifier && (s_one_verifier != nullptr) && (s_one_verifier_pre != nullptr)) {
        const dl::detect::result_t &verify_detection =
            (chosen != nullptr) ? chosen->detection : tracked_detection;
        const int64_t verifier_start_us = esp_timer_get_time();
        const float one_probability = run_one_verifier(img, verify_detection);
        const int64_t verifier_done_us = esp_timer_get_time();
        result->verifier_us = static_cast<uint32_t>(verifier_done_us - verifier_start_us);
        result->verifier_one_score = one_probability;
        if (one_probability >= kOneVerifierThreshold) {
            set_gesture_name(result, "one", one_probability);
            result->verifier_used = true;
            return ESP_OK;
        }
    }

    if (chosen == nullptr) {
        set_gesture_name(result, "unknown", 0.0f);
        return ESP_OK;
    }
    set_gesture_name(result, chosen->classification.cat_name, chosen->classification.score);
    return ESP_OK;
}
