/**
 * @file hand_tracker.c
 * @brief 双门限起轨 + 空间关联 + 有限帧保持的轻量手部轨迹管理。
 */

#include "hand_tracker.h"

#include <string.h>

static float _max_f(float a, float b)
{
    return (a > b) ? a : b;
}

static float _center_x(float x, float w)
{
    return x + (w * 0.5f);
}

static float _center_y(float y, float h)
{
    return y + (h * 0.5f);
}

static float _center_dist2(int16_t ax, int16_t ay, int16_t aw, int16_t ah,
                           const hand_tracker_detection_t *det)
{
    const float dx = _center_x((float)det->box_x, (float)det->box_w) -
                     _center_x((float)ax, (float)aw);
    const float dy = _center_y((float)det->box_y, (float)det->box_h) -
                     _center_y((float)ay, (float)ah);
    return (dx * dx) + (dy * dy);
}

static bool _size_compatible(int16_t aw, int16_t ah,
                             const hand_tracker_detection_t *det)
{
    const float rw = (float)det->box_w / (float)aw;
    const float rh = (float)det->box_h / (float)ah;

    return (rw >= HAND_TRACKER_SIZE_RATIO_MIN) &&
           (rw <= HAND_TRACKER_SIZE_RATIO_MAX) &&
           (rh >= HAND_TRACKER_SIZE_RATIO_MIN) &&
           (rh <= HAND_TRACKER_SIZE_RATIO_MAX);
}

static bool _within_gate(int16_t ax, int16_t ay, int16_t aw, int16_t ah,
                         const hand_tracker_detection_t *det)
{
    const float gate = (HAND_TRACKER_GATE_SIZE_FACTOR *
                        _max_f((float)aw, (float)ah)) +
                       HAND_TRACKER_GATE_MIN_PX;

    return _size_compatible(aw, ah, det) &&
           (_center_dist2(ax, ay, aw, ah, det) <= (gate * gate));
}

static float _iou(int16_t ax, int16_t ay, int16_t aw, int16_t ah,
                  const hand_tracker_detection_t *det)
{
    const int32_t x1 = (ax > det->box_x) ? ax : det->box_x;
    const int32_t y1 = (ay > det->box_y) ? ay : det->box_y;
    const int32_t ax2 = (int32_t)ax + aw;
    const int32_t ay2 = (int32_t)ay + ah;
    const int32_t dx2 = (int32_t)det->box_x + det->box_w;
    const int32_t dy2 = (int32_t)det->box_y + det->box_h;
    const int32_t x2 = (ax2 < dx2) ? ax2 : dx2;
    const int32_t y2 = (ay2 < dy2) ? ay2 : dy2;
    const int32_t iw = x2 - x1;
    const int32_t ih = y2 - y1;
    const float inter = (float)((iw > 0) ? iw : 0) * (float)((ih > 0) ? ih : 0);
    const float uni = (float)aw * (float)ah + (float)det->box_w * (float)det->box_h - inter;

    return (uni > 0.0f) ? (inter / uni) : 0.0f;
}

static void _set_tracked_box(hand_tracker_t *tracker,
                             const hand_tracker_detection_t *det)
{
    tracker->box_x = det->box_x;
    tracker->box_y = det->box_y;
    tracker->box_w = det->box_w;
    tracker->box_h = det->box_h;
    tracker->hand_score = det->score;
}

static void _emit_tracked(hand_tracker_t *tracker, hand_tracker_output_t *out,
                          bool was_coasting)
{
    out->state = HAND_TRACKER_STATE_TRACKING;
    out->hand_found = true;
    out->measured = true;
    out->coasting = false;
    out->reacquired = was_coasting;
    out->misses = 0;
    out->box_x = tracker->box_x;
    out->box_y = tracker->box_y;
    out->box_w = tracker->box_w;
    out->box_h = tracker->box_h;
    out->hand_score = tracker->hand_score;
}

static void _update_acquire(hand_tracker_t *tracker,
                            const hand_tracker_detection_t *detections,
                            size_t count, hand_tracker_output_t *out)
{
    const hand_tracker_detection_t *strongest = NULL;
    const hand_tracker_detection_t *chosen = NULL;

    for (size_t i = 0; i < count; ++i) {
        const hand_tracker_detection_t *det = &detections[i];
        if (det->score < HAND_TRACKER_ACQUIRE_SCORE) {
            continue;
        }
        if ((strongest == NULL) || (det->score > strongest->score)) {
            strongest = det;
        }
    }

    if (strongest == NULL) {
        tracker->pending_valid = false;
        tracker->state = HAND_TRACKER_STATE_SEARCH;
        out->state = HAND_TRACKER_STATE_SEARCH;
        return;
    }

    if (strongest->score >= HAND_TRACKER_ACQUIRE_FAST_SCORE) {
        /* 高置信候选不等待第二帧，避免明显的手势起步延迟。 */
        chosen = strongest;
    } else if (tracker->pending_valid) {
        /* 中分候选只与上一帧 pending 做一对一相容确认，选其中分数最高者。 */
        for (size_t i = 0; i < count; ++i) {
            const hand_tracker_detection_t *det = &detections[i];
            if (det->score < HAND_TRACKER_ACQUIRE_SCORE) {
                continue;
            }
            if (!_within_gate(tracker->pending.box_x, tracker->pending.box_y,
                              tracker->pending.box_w, tracker->pending.box_h, det)) {
                continue;
            }
            if ((chosen == NULL) || (det->score > chosen->score)) {
                chosen = det;
            }
        }
    }

    if (chosen == NULL) {
        /* 本帧仍不可信：记住最强中分候选，等待下一帧一致性确认。 */
        tracker->pending = *strongest;
        tracker->pending_valid = true;
        tracker->state = HAND_TRACKER_STATE_ACQUIRING;
        out->state = HAND_TRACKER_STATE_ACQUIRING;
        return;
    }

    _set_tracked_box(tracker, chosen);
    tracker->state = HAND_TRACKER_STATE_TRACKING;
    tracker->pending_valid = false;
    tracker->misses = 0;
    _emit_tracked(tracker, out, false);
    out->acquired = true;
}

static void _update_tracking(hand_tracker_t *tracker,
                             const hand_tracker_detection_t *detections,
                             size_t count, hand_tracker_output_t *out)
{
    const hand_tracker_detection_t *best_overlap = NULL;
    const hand_tracker_detection_t *best_near = NULL;
    float best_iou = 0.0f;
    float best_dist2 = 0.0f;

    for (size_t i = 0; i < count; ++i) {
        const hand_tracker_detection_t *det = &detections[i];
        float iou;
        float dist2;

        if (det->score < HAND_TRACKER_KEEP_SCORE) {
            continue;
        }
        if (!_within_gate(tracker->box_x, tracker->box_y,
                          tracker->box_w, tracker->box_h, det)) {
            continue;
        }

        iou = _iou(tracker->box_x, tracker->box_y,
                   tracker->box_w, tracker->box_h, det);
        dist2 = _center_dist2(tracker->box_x, tracker->box_y,
                              tracker->box_w, tracker->box_h, det);

        /* 优先大重叠；重叠相同时选分数高者。 */
        if (iou >= 0.05f) {
            if ((best_overlap == NULL) || (iou > best_iou) ||
                ((iou == best_iou) && (det->score > best_overlap->score))) {
                best_overlap = det;
                best_iou = iou;
            }
        }
        /* 快速运动时两框可能不重叠；只有没有重叠候选才用最近中心兜底。 */
        if ((best_near == NULL) || (dist2 < best_dist2) ||
            ((dist2 == best_dist2) && (det->score > best_near->score))) {
            best_near = det;
            best_dist2 = dist2;
        }
    }

    const hand_tracker_detection_t *matched =
        (best_overlap != NULL) ? best_overlap : best_near;

    if (matched != NULL) {
        const bool was_coasting = (tracker->state == HAND_TRACKER_STATE_COASTING);
        _set_tracked_box(tracker, matched);
        tracker->state = HAND_TRACKER_STATE_TRACKING;
        tracker->misses = 0;
        _emit_tracked(tracker, out, was_coasting);
        return;
    }

    /* 本帧没有可关联候选：先进入/保持 COAST，超过上限才真正失锁。 */
    if (tracker->state == HAND_TRACKER_STATE_TRACKING) {
        tracker->misses = 1u;
        tracker->state = HAND_TRACKER_STATE_COASTING;
        out->coast_started = true;
    } else if (tracker->misses < 255u) {
        tracker->misses++;
    }

    if (tracker->misses <= HAND_TRACKER_COAST_MAX_FRAMES) {
        out->state = HAND_TRACKER_STATE_COASTING;
        out->hand_found = true;
        out->coasting = true;
        out->misses = tracker->misses;
        out->box_x = tracker->box_x;
        out->box_y = tracker->box_y;
        out->box_w = tracker->box_w;
        out->box_h = tracker->box_h;
        out->hand_score = tracker->hand_score;
        return;
    }

    /* 保持结束：本帧报告 lost，下一帧重新从 SEARCH 起轨。 */
    tracker->state = HAND_TRACKER_STATE_SEARCH;
    tracker->pending_valid = false;
    tracker->misses = 0;
    tracker->hand_score = 0.0f;
    out->state = HAND_TRACKER_STATE_SEARCH;
    out->lost = true;
    out->hand_score = 0.0f;
}

void hand_tracker_init(hand_tracker_t *tracker)
{
    if (tracker != NULL) {
        memset(tracker, 0, sizeof(*tracker));
        tracker->state = HAND_TRACKER_STATE_SEARCH;
    }
}

void hand_tracker_update(hand_tracker_t *tracker,
                         const hand_tracker_detection_t *detections,
                         size_t count, hand_tracker_output_t *output)
{
    if ((tracker == NULL) || (output == NULL)) {
        return;
    }

    memset(output, 0, sizeof(*output));
    output->state = tracker->state;

    if (count > HAND_TRACKER_MAX_DETECTIONS) {
        count = HAND_TRACKER_MAX_DETECTIONS;
    }
    if ((detections == NULL) || (count == 0u)) {
        detections = NULL;
        count = 0u;
    }

    if ((tracker->state == HAND_TRACKER_STATE_SEARCH) ||
        (tracker->state == HAND_TRACKER_STATE_ACQUIRING)) {
        _update_acquire(tracker, detections, count, output);
    } else {
        _update_tracking(tracker, detections, count, output);
    }
}
