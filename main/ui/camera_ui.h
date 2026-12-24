/**
 * @file camera_ui.h
 * @brief 摄像头预览界面：只负责 LVGL 视图，不访问摄像头或其他硬件。
 *
 * 依赖：LVGL。调用上下文：LVGL 任务（与 lv_task_handler 同一线程）。
 * 后续摄像头服务通过 camera_ui_set_state() 通知链路状态，并把画面渲染到
 * camera_ui_get_preview_surface() 返回的图层。
 */
#ifndef CAMERA_UI_H
#define CAMERA_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl/lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 供外部读写的界面状态；当前固件只使用 CAMERA_UI_STATE_OFFLINE。 */
typedef enum {
    CAMERA_UI_STATE_OFFLINE = 0,
    CAMERA_UI_STATE_READY,
    CAMERA_UI_STATE_ERROR,
} camera_ui_state_t;

/** 单实例、不透明句柄，内部控件由 camera_ui.c 私有管理。 */
typedef struct camera_ui camera_ui_t;

/** 一帧手势识别结果，供状态栏和取景框叠加层使用。 */
typedef struct {
    bool hand_found;
    int16_t box_x;
    int16_t box_y;
    int16_t box_w;
    int16_t box_h;
    const char *gesture_name;
    float score;
} camera_ui_gesture_result_t;

/**
 * @brief 创建 320x480 摄像头预览视图。
 * @param parent 父对象，通常为 lv_scr_act()；调用前需完成 LVGL 显示初始化。
 * @return 成功返回界面句柄；parent 为空、已创建或内存不足时返回 NULL。
 * @note 仅允许在 LVGL 任务中调用，只创建一次。
 */
camera_ui_t *camera_ui_create(lv_obj_t *parent);

/**
 * @brief 切换链路状态并更新预览占位层。
 * @return 状态有效且界面已创建返回 true，否则返回 false（不修改现有界面）。
 * @note 仅允许在 LVGL 任务中调用。这里不探测摄像头，不执行拍摄。
 */
bool camera_ui_set_state(camera_ui_t *ui, camera_ui_state_t state);

/**
 * @brief 把一帧原生 LVGL RGB565 画面显示在取景窗口内（居中，溢出部分由窗口裁切）。
 * @param pixels 像素缓冲，宽 x 高，RGB565 小端；UI 不复制，必须在下次调用前保持有效。
 * @return 参数或界面无效返回 false，否则返回 true。
 * @note 仅允许在 LVGL 任务中调用；调用方随后应调用 lv_refr_now() 再释放相机帧缓冲。
 *       画面层位于九宫格和取景角标下方；离线/错误状态不会显示它。
 */
bool camera_ui_set_preview_frame(camera_ui_t *ui, const uint16_t *pixels,
                                 uint16_t width, uint16_t height);

/**
 * @brief 在手势结果状态栏显示类别/分数，并同步取景框中的手部检测框。
 * @param result 当前帧的检测与最近一次分类结果；gesture_name 可为 "no_hand"。
 * @note 仅允许在 LVGL 任务中调用。未检测到手时隐藏检测框。
 */
bool camera_ui_set_gesture_result(camera_ui_t *ui,
                                  const camera_ui_gesture_result_t *result);

/**
 * @brief 取得供摄像头画面渲染的图层（位于取景网格和角标下方）。
 * @return 界面句柄有效时返回 LVGL 对象；否则返回 NULL。
 * @note 该对象归 camera_ui 模块所有，调用方不得删除；只能在 LVGL 任务中操作。
 */
lv_obj_t *camera_ui_get_preview_surface(camera_ui_t *ui);

#ifdef __cplusplus
}
#endif

#endif /* CAMERA_UI_H */
