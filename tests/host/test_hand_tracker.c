/* Host unit test for the pure-C hand tracker. Build with MinGW/GCC:
 *   gcc -std=c11 -Wall -Wextra -I main/tracking tests/host/test_hand_tracker.c \
 *       main/tracking/hand_tracker.c -o hand_tracker_test.exe
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "hand_tracker.h"

static hand_tracker_detection_t det(float score, int x, int y, int w, int h)
{
    hand_tracker_detection_t d = {
        .score = score, .box_x = (int16_t)x, .box_y = (int16_t)y,
        .box_w = (int16_t)w, .box_h = (int16_t)h,
    };
    return d;
}

static void check_box(const hand_tracker_output_t *out, int x, int y, int w, int h)
{
    assert(out->box_x == x);
    assert(out->box_y == y);
    assert(out->box_w == w);
    assert(out->box_h == h);
}

static void test_high_score_acquires_immediately(void)
{
    hand_tracker_t t;
    hand_tracker_output_t o;
    hand_tracker_detection_t d[1] = {det(0.50f, 100, 50, 120, 140)};
    hand_tracker_init(&t);
    hand_tracker_update(&t, d, 1, &o);
    assert(o.state == HAND_TRACKER_STATE_TRACKING);
    assert(o.hand_found && o.measured && o.acquired && !o.coasting);
    check_box(&o, 100, 50, 120, 140);
    assert(o.hand_score == 0.50f);
    printf("PASS high-score immediate acquire\n");
}

static void test_weak_requires_two_consistent_frames(void)
{
    hand_tracker_t t;
    hand_tracker_output_t o;
    hand_tracker_detection_t a[1] = {det(0.24f, 100, 50, 120, 140)};
    hand_tracker_detection_t far[1] = {det(0.24f, 260, 10, 40, 50)};
    hand_tracker_detection_t b[1] = {det(0.23f, 108, 54, 122, 138)};
    hand_tracker_init(&t);
    hand_tracker_update(&t, a, 1, &o);
    assert(o.state == HAND_TRACKER_STATE_ACQUIRING && !o.hand_found && !o.acquired);
    hand_tracker_update(&t, far, 1, &o);
    assert(o.state == HAND_TRACKER_STATE_ACQUIRING && !o.hand_found);
    hand_tracker_update(&t, b, 1, &o);
    assert(o.state == HAND_TRACKER_STATE_ACQUIRING && !o.hand_found);
    hand_tracker_update(&t, a, 1, &o);
    assert(o.state == HAND_TRACKER_STATE_TRACKING && o.hand_found && o.acquired);
    check_box(&o, 100, 50, 120, 140);
    printf("PASS weak candidate requires consistent second frame\n");
}

static void test_coast_two_frames_then_lost(void)
{
    hand_tracker_t t;
    hand_tracker_output_t o;
    hand_tracker_detection_t d[1] = {det(0.50f, 100, 50, 120, 140)};
    hand_tracker_init(&t);
    hand_tracker_update(&t, d, 1, &o);
    assert(o.hand_found && o.measured && o.acquired);

    hand_tracker_update(&t, NULL, 0, &o);
    assert(o.state == HAND_TRACKER_STATE_COASTING && o.hand_found && o.coasting);
    assert(!o.measured && o.coast_started && !o.lost && o.misses == 1u);
    check_box(&o, 100, 50, 120, 140);
    assert(o.hand_score == 0.50f);

    hand_tracker_update(&t, NULL, 0, &o);
    assert(o.hand_found && o.coasting && !o.coast_started && !o.lost && o.misses == 2u);
    check_box(&o, 100, 50, 120, 140);

    hand_tracker_update(&t, NULL, 0, &o);
    assert(!o.hand_found && o.lost && o.state == HAND_TRACKER_STATE_SEARCH);
    assert(o.box_w == 0 && o.hand_score == 0.0f);
    printf("PASS two coast frames held then lost\n");
}

static void test_low_score_nearby_measurement_keeps_tracking(void)
{
    hand_tracker_t t;
    hand_tracker_output_t o;
    hand_tracker_detection_t hi[1] = {det(0.50f, 100, 50, 120, 140)};
    hand_tracker_detection_t lo[1] = {det(0.16f, 104, 52, 120, 140)};
    hand_tracker_init(&t);
    hand_tracker_update(&t, hi, 1, &o);
    hand_tracker_update(&t, lo, 1, &o);
    assert(o.hand_found && o.measured && !o.coasting && !o.coast_started);
    check_box(&o, 104, 52, 120, 140);
    assert(o.hand_score == 0.16f);
    printf("PASS low-score nearby candidate continues track\n");
}

static void test_far_or_wrong_size_candidate_rejected(void)
{
    hand_tracker_t t;
    hand_tracker_output_t o;
    hand_tracker_detection_t hi[1] = {det(0.50f, 100, 50, 120, 140)};
    hand_tracker_detection_t far[1] = {det(0.90f, 0, 0, 80, 80)};
    hand_tracker_detection_t tiny[1] = {det(0.90f, 150, 100, 20, 20)};
    hand_tracker_init(&t);
    hand_tracker_update(&t, hi, 1, &o);
    hand_tracker_update(&t, far, 1, &o);
    assert(o.coasting && o.coast_started && !o.measured);
    check_box(&o, 100, 50, 120, 140);
    hand_tracker_update(&t, tiny, 1, &o);
    assert(o.coasting && o.misses == 2u);
    check_box(&o, 100, 50, 120, 140);
    printf("PASS far / wrong-size candidates rejected\n");
}

static void test_reacquire_during_coast(void)
{
    hand_tracker_t t;
    hand_tracker_output_t o;
    hand_tracker_detection_t a[1] = {det(0.50f, 100, 50, 120, 140)};
    hand_tracker_detection_t b[1] = {det(0.24f, 108, 53, 122, 140)};
    hand_tracker_init(&t);
    hand_tracker_update(&t, a, 1, &o);
    hand_tracker_update(&t, NULL, 0, &o);
    assert(o.coasting && o.coast_started);
    hand_tracker_update(&t, b, 1, &o);
    assert(o.hand_found && o.measured && !o.coasting);
    assert(o.reacquired && !o.acquired && o.misses == 0u);
    check_box(&o, 108, 53, 122, 140);
    printf("PASS reacquire during coast without new acquisition delay\n");
}

static void test_isolated_weak_frames_never_lock(void)
{
    hand_tracker_t t;
    hand_tracker_output_t o;
    hand_tracker_detection_t a[1] = {det(0.24f, 100, 50, 120, 140)};
    hand_tracker_init(&t);
    for (int i = 0; i < 20; ++i) {
        hand_tracker_update(&t, a, 1, &o);
        assert(!o.hand_found && !o.measured && o.state == HAND_TRACKER_STATE_ACQUIRING);
        hand_tracker_update(&t, NULL, 0, &o);
        assert(!o.hand_found && o.state == HAND_TRACKER_STATE_SEARCH);
    }
    printf("PASS isolated weak candidates reset instead of locking\n");
}

int main(void)
{
    test_high_score_acquires_immediately();
    test_weak_requires_two_consistent_frames();
    test_coast_two_frames_then_lost();
    test_low_score_nearby_measurement_keeps_tracking();
    test_far_or_wrong_size_candidate_rejected();
    test_reacquire_during_coast();
    test_isolated_weak_frames_never_lock();
    printf("ALL HAND TRACKER HOST TESTS PASSED\n");
    return 0;
}
