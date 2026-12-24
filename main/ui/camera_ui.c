/**
 * @file camera_ui.c
 * @brief 320x480 Vision Pilot 摄像头预览界面（LVGL 8.4，纯视图层）。
 *
 * 布局（由上到下）：
 *   0..56    品牌抬头 + 摄像头状态胶囊
 *   68..290  296x222 取景窗（OV3660 居中裁切），四角三角形角标 + 中央准星
 *   300..390 GESTURE 识别结果卡：类别、置信度、进度条
 *   402..468 遥测卡：手部检测分数、水平/垂直跟踪误差
 */

#include "camera_ui.h"

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- 配色：深色仪器面板，青绿色只用于在线状态与有效手势 ---- */
#define CAMERA_UI_COLOR_BG             0x060B13u
#define CAMERA_UI_COLOR_BG_TOP         0x091422u
#define CAMERA_UI_COLOR_VIEWPORT       0x0A131Eu
#define CAMERA_UI_COLOR_SURFACE        0x0E1A29u
#define CAMERA_UI_COLOR_BORDER         0x203349u
#define CAMERA_UI_COLOR_TRACK          0x1A2B3Eu
#define CAMERA_UI_COLOR_DIVIDER        0x1B2C40u
#define CAMERA_UI_COLOR_TEXT           0xF2F7FBu
#define CAMERA_UI_COLOR_TEXT_SOFT      0xB7C8D8u
#define CAMERA_UI_COLOR_MUTED          0x7F94AAu
#define CAMERA_UI_COLOR_ACCENT         0x5BE7D0u
#define CAMERA_UI_COLOR_ACCENT_DARK    0x25B7A8u
#define CAMERA_UI_COLOR_INACTIVE_BAR   0x4A6076u
#define CAMERA_UI_COLOR_AMBER          0xFFB45Cu
#define CAMERA_UI_COLOR_AMBER_BG       0x2E2114u
#define CAMERA_UI_COLOR_AMBER_BORDER   0x5A4224u
#define CAMERA_UI_COLOR_ERROR          0xFF6B78u
#define CAMERA_UI_COLOR_ERROR_BG       0x32171Fu
#define CAMERA_UI_COLOR_ERROR_BORDER   0x642A38u
#define CAMERA_UI_COLOR_ACCENT_BG      0x0E2C2Bu
#define CAMERA_UI_COLOR_ACCENT_BORDER  0x1B574Fu
#define CAMERA_UI_COLOR_ICON_BG        0x111E2Eu
#define CAMERA_UI_COLOR_ICON_BORDER    0x263C52u

/* ---- 布局：取景窗尺寸/位置保持原来的 296x222，其余模块重排 ---- */
#define CAMERA_UI_WIDTH_PX             320
#define CAMERA_UI_HEIGHT_PX            480
#define CAMERA_UI_MARGIN_PX            12
#define CAMERA_UI_PREVIEW_X_PX         12
#define CAMERA_UI_PREVIEW_Y_PX         68
#define CAMERA_UI_PREVIEW_WIDTH_PX     296
#define CAMERA_UI_PREVIEW_HEIGHT_PX    222
#define CAMERA_UI_GESTURE_Y_PX         300
#define CAMERA_UI_GESTURE_HEIGHT_PX    90
#define CAMERA_UI_METRICS_Y_PX         402
#define CAMERA_UI_METRICS_HEIGHT_PX    66
#define CAMERA_UI_GESTURE_BAR_W_PX     264

/* 四角三角形：直角贴着各自取景角，斜边朝向画面中心。 */
#define CAMERA_UI_CORNER_LEG_PX        22
#define CAMERA_UI_CORNER_INSET_PX      10

#if LV_COLOR_DEPTH != 16
#error "The camera preview frame path expects LV_COLOR_DEPTH == 16 (RGB565)."
#endif

/* ---- 模块内部对象关系 ---- */
struct camera_ui {
    lv_obj_t *root;
    lv_obj_t *preview_surface;
    lv_obj_t *preview_image;
    lv_obj_t *detection_box;
    lv_img_dsc_t preview_descriptor;

    lv_obj_t *status_chip;
    lv_obj_t *status_dot;
    lv_obj_t *status_label;

    lv_obj_t *placeholder;
    lv_obj_t *placeholder_icon;
    lv_obj_t *placeholder_slash;
    lv_obj_t *placeholder_title;
    lv_obj_t *placeholder_hint;

    lv_obj_t *gesture_name;
    lv_obj_t *gesture_percent;
    lv_obj_t *gesture_fill;
    lv_obj_t *hand_value;
    lv_obj_t *offset_x_value;
    lv_obj_t *offset_y_value;

    /* 每帧都会调用更新接口；只有显示值变了才写 LVGL，避免无谓重绘。 */
    char shown_name[24];
    char shown_percent[8];
    char shown_hand[8];
    char shown_offset_x[12];
    char shown_offset_y[12];
    int shown_name_font;
    uint32_t shown_name_color;
    uint32_t shown_percent_color;
    uint32_t shown_fill_color;
    uint32_t shown_metric_color;
    int shown_fill_width;
};

static camera_ui_t s_camera_ui;

typedef struct {
    const char *status;
    const char *placeholder_title;
    const char *placeholder_hint;
    const char *placeholder_symbol;
    uint32_t state_color;
    uint32_t chip_bg;
    uint32_t chip_border;
    bool show_placeholder;
    bool show_slash;
} camera_ui_state_style_t;

static const camera_ui_state_style_t s_state_styles[] = {
    [CAMERA_UI_STATE_OFFLINE] = {
        "OFFLINE", "NO CAMERA SIGNAL", "Waiting for video input", LV_SYMBOL_VIDEO,
        CAMERA_UI_COLOR_AMBER, CAMERA_UI_COLOR_AMBER_BG, CAMERA_UI_COLOR_AMBER_BORDER,
        true, true,
    },
    [CAMERA_UI_STATE_READY] = {
        "LIVE", "", "", LV_SYMBOL_VIDEO,
        CAMERA_UI_COLOR_ACCENT, CAMERA_UI_COLOR_ACCENT_BG, CAMERA_UI_COLOR_ACCENT_BORDER,
        false, false,
    },
    [CAMERA_UI_STATE_ERROR] = {
        "ERROR", "CAMERA ERROR", "Check the camera connection", LV_SYMBOL_WARNING,
        CAMERA_UI_COLOR_ERROR, CAMERA_UI_COLOR_ERROR_BG, CAMERA_UI_COLOR_ERROR_BORDER,
        true, false,
    },
};

/* ---- 四角三角形蒙版（ALPHA_8BIT + recolor，4 个角分别是镜像而非复制） ----
 * 顺序：0 左上、1 右上、2 左下、3 右下。每个像素用 4x4 子采样抗锯齿。
 * 0 号 ◤ 与 1 号 ◥、2 号 ◣、3 号 ◢ 的斜边方向两两对称。
 */
static uint8_t s_corner_masks[4][CAMERA_UI_CORNER_LEG_PX * CAMERA_UI_CORNER_LEG_PX];
static lv_img_dsc_t s_corner_descriptors[4];
static bool s_corner_masks_ready;

static void _build_corner_masks(void)
{
    const int leg = CAMERA_UI_CORNER_LEG_PX;

    if (s_corner_masks_ready) {
        return;
    }

    for (int corner = 0; corner < 4; ++corner) {
        for (int y = 0; y < leg; ++y) {
            for (int x = 0; x < leg; ++x) {
                int inside = 0;

                /* 子采样判断像素覆盖，得到平滑的斜边。 */
                for (int sy = 0; sy < 4; ++sy) {
                    for (int sx = 0; sx < 4; ++sx) {
                        const float px = (float)x + ((float)sx + 0.5f) * 0.25f;
                        const float py = (float)y + ((float)sy + 0.5f) * 0.25f;
                        bool hit;

                        if (corner == 0) {
                            hit = (px + py) < (float)leg;          /* ◤ 左上 */
                        } else if (corner == 1) {
                            hit = py < px;                         /* ◥ 右上 */
                        } else if (corner == 2) {
                            hit = px < py;                         /* ◣ 左下 */
                        } else {
                            hit = (px + py) > (float)leg;          /* ◢ 右下 */
                        }
                        inside += hit ? 1 : 0;
                    }
                }

                s_corner_masks[corner][y * leg + x] = (uint8_t)((inside * 255) / 16);
            }
        }

        lv_img_dsc_t *descriptor = &s_corner_descriptors[corner];
        memset(descriptor, 0, sizeof(*descriptor));
        descriptor->header.always_zero = 0;
        descriptor->header.reserved = 0;
        descriptor->header.w = leg;
        descriptor->header.h = leg;
        descriptor->header.cf = LV_IMG_CF_ALPHA_8BIT;
        descriptor->data_size = (uint32_t)(leg * leg);
        descriptor->data = s_corner_masks[corner];
    }

    s_corner_masks_ready = true;
}

/* ---- 小型控件工具 ---- */
static lv_obj_t *_create_box(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                             lv_coord_t width, lv_coord_t height,
                             uint32_t background, lv_opa_t background_opacity,
                             lv_coord_t radius)
{
    lv_obj_t *box = lv_obj_create(parent);

    lv_obj_remove_style_all(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, width, height);
    lv_obj_set_style_bg_color(box, lv_color_hex(background), 0);
    lv_obj_set_style_bg_opa(box, background_opacity, 0);
    lv_obj_set_style_radius(box, radius, 0);
    lv_obj_set_style_pad_all(box, 0, 0);

    return box;
}

static void _set_border(lv_obj_t *object, uint32_t color, lv_coord_t width)
{
    lv_obj_set_style_border_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_border_width(object, width, 0);
    lv_obj_set_style_border_opa(object, LV_OPA_COVER, 0);
}

static lv_obj_t *_create_label(lv_obj_t *parent, const char *text,
                               const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);

    lv_obj_remove_style_all(label);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_opa(label, LV_OPA_COVER, 0);
    lv_label_set_text(label, text);

    return label;
}

static bool _set_text_if_changed(lv_obj_t *label, char *cache,
                                 size_t cache_size, const char *text)
{
    if (strcmp(cache, text) == 0) {
        return false;
    }
    lv_label_set_text(label, text);
    strncpy(cache, text, cache_size - 1u);
    cache[cache_size - 1u] = '\0';
    return true;
}

/* ---- 顶部：品牌抬头 + 动态状态胶囊 ---- */
static void _create_header(camera_ui_t *ui)
{
    lv_obj_t *brand_tile;
    lv_obj_t *brand_icon;
    lv_obj_t *title;
    lv_obj_t *subtitle;

    brand_tile = _create_box(ui->root, 16, 13, 36, 36,
                             CAMERA_UI_COLOR_ACCENT, LV_OPA_COVER, 11);
    lv_obj_set_style_bg_grad_color(brand_tile,
                                   lv_color_hex(CAMERA_UI_COLOR_ACCENT_DARK), 0);
    lv_obj_set_style_bg_grad_dir(brand_tile, LV_GRAD_DIR_VER, 0);
    brand_icon = _create_label(brand_tile, LV_SYMBOL_VIDEO,
                               &lv_font_montserrat_22,
                               CAMERA_UI_COLOR_BG);
    lv_obj_center(brand_icon);

    title = _create_label(ui->root, "Vision Pilot", &lv_font_montserrat_22,
                          CAMERA_UI_COLOR_TEXT);
    lv_obj_set_pos(title, 62, 8);

    subtitle = _create_label(ui->root, "GESTURE GIMBAL", &lv_font_montserrat_12,
                             CAMERA_UI_COLOR_MUTED);
    lv_obj_set_pos(subtitle, 63, 38);
    lv_obj_set_style_text_letter_space(subtitle, 1, 0);

    /* 状态胶囊：三个状态下的底色、描边、文字色都由 set_state 切换。 */
    ui->status_chip = _create_box(ui->root, 216, 14, 88, 32,
                                  CAMERA_UI_COLOR_ACCENT_BG, LV_OPA_COVER, 16);
    _set_border(ui->status_chip, CAMERA_UI_COLOR_ACCENT_BORDER, 1);

    ui->status_dot = _create_box(ui->status_chip, 13, 13, 6, 6,
                                 CAMERA_UI_COLOR_ACCENT, LV_OPA_COVER,
                                 LV_RADIUS_CIRCLE);
    ui->status_label = _create_label(ui->status_chip, "LIVE",
                                     &lv_font_montserrat_12,
                                     CAMERA_UI_COLOR_ACCENT);
    lv_obj_set_pos(ui->status_label, 27, 8);
    lv_obj_set_style_text_letter_space(ui->status_label, 1, 0);

    _create_box(ui->root, 16, 57, CAMERA_UI_WIDTH_PX - 32, 1,
                CAMERA_UI_COLOR_BORDER, LV_OPA_50, 0);
}

/* ---- 取景窗：中央准星与四个方向的三角形角标 ---- */
static void _create_reticle(lv_obj_t *viewport)
{
    const lv_coord_t cx = CAMERA_UI_PREVIEW_WIDTH_PX / 2;
    const lv_coord_t cy = CAMERA_UI_PREVIEW_HEIGHT_PX / 2;
    const lv_coord_t arm = 10;
    const lv_coord_t gap = 5;
    const lv_coord_t thick = 2;

    _create_box(viewport, cx - gap - arm, cy - (thick / 2), arm, thick,
                CAMERA_UI_COLOR_ACCENT, LV_OPA_60, 0);
    _create_box(viewport, cx + gap, cy - (thick / 2), arm, thick,
                CAMERA_UI_COLOR_ACCENT, LV_OPA_60, 0);
    _create_box(viewport, cx - (thick / 2), cy - gap - arm, thick, arm,
                CAMERA_UI_COLOR_ACCENT, LV_OPA_60, 0);
    _create_box(viewport, cx - (thick / 2), cy + gap, thick, arm,
                CAMERA_UI_COLOR_ACCENT, LV_OPA_60, 0);
    _create_box(viewport, cx - 2, cy - 2, 4, 4,
                CAMERA_UI_COLOR_ACCENT, LV_OPA_COVER, LV_RADIUS_CIRCLE);
}

static void _create_corner_marks(lv_obj_t *viewport)
{
    const int leg = CAMERA_UI_CORNER_LEG_PX;
    const int inset = CAMERA_UI_CORNER_INSET_PX;
    const lv_coord_t x_pos[4] = {
        inset,
        CAMERA_UI_PREVIEW_WIDTH_PX - inset - leg,
        inset,
        CAMERA_UI_PREVIEW_WIDTH_PX - inset - leg,
    };
    const lv_coord_t y_pos[4] = {
        inset,
        inset,
        CAMERA_UI_PREVIEW_HEIGHT_PX - inset - leg,
        CAMERA_UI_PREVIEW_HEIGHT_PX - inset - leg,
    };

    _build_corner_masks();

    for (int corner = 0; corner < 4; ++corner) {
        lv_obj_t *mark = lv_img_create(viewport);

        lv_obj_remove_style_all(mark);
        lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_img_set_src(mark, &s_corner_descriptors[corner]);
        lv_obj_set_pos(mark, x_pos[corner], y_pos[corner]);
        lv_obj_set_style_img_recolor(mark, lv_color_hex(CAMERA_UI_COLOR_ACCENT), 0);
        lv_obj_set_style_img_recolor_opa(mark, LV_OPA_COVER, 0);
        lv_obj_set_style_img_opa(mark, LV_OPA_90, 0);
    }
}

static void _create_placeholder(camera_ui_t *ui)
{
    const lv_coord_t tile_size = 72;
    lv_obj_t *tile;

    ui->placeholder = _create_box(ui->preview_surface, 0, 0,
                                  CAMERA_UI_PREVIEW_WIDTH_PX,
                                  CAMERA_UI_PREVIEW_HEIGHT_PX,
                                  CAMERA_UI_COLOR_VIEWPORT,
                                  LV_OPA_COVER, 0);

    tile = _create_box(ui->placeholder,
                       (CAMERA_UI_PREVIEW_WIDTH_PX - tile_size) / 2, 42,
                       tile_size, tile_size,
                       CAMERA_UI_COLOR_ICON_BG, LV_OPA_COVER, 22);
    _set_border(tile, CAMERA_UI_COLOR_ICON_BORDER, 1);

    ui->placeholder_icon = _create_label(tile, LV_SYMBOL_VIDEO,
                                         &lv_font_montserrat_32,
                                         CAMERA_UI_COLOR_AMBER);
    lv_obj_center(ui->placeholder_icon);

    /* 离线时给摄像机图标加一条斜杠；错误态改用警告感叹号，不显示斜杠。 */
    {
        static const lv_point_t slash_points[] = {
            {14, 58},
            {58, 14},
        };
        ui->placeholder_slash = lv_line_create(ui->placeholder);
        lv_obj_remove_style_all(ui->placeholder_slash);
        lv_obj_clear_flag(ui->placeholder_slash, LV_OBJ_FLAG_CLICKABLE);
        lv_line_set_points(ui->placeholder_slash, slash_points, 2);
        lv_obj_set_pos(ui->placeholder_slash,
                       (CAMERA_UI_PREVIEW_WIDTH_PX - tile_size) / 2, 42);
        lv_obj_set_style_line_width(ui->placeholder_slash, 3, 0);
        lv_obj_set_style_line_color(ui->placeholder_slash,
                                    lv_color_hex(CAMERA_UI_COLOR_AMBER), 0);
        lv_obj_set_style_line_opa(ui->placeholder_slash, LV_OPA_COVER, 0);
        lv_obj_set_style_line_rounded(ui->placeholder_slash, true, 0);
    }

    ui->placeholder_title = _create_label(ui->placeholder, "",
                                          &lv_font_montserrat_16,
                                          CAMERA_UI_COLOR_AMBER);
    lv_obj_set_width(ui->placeholder_title, CAMERA_UI_PREVIEW_WIDTH_PX);
    lv_obj_set_pos(ui->placeholder_title, 0, 130);
    lv_obj_set_style_text_align(ui->placeholder_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_letter_space(ui->placeholder_title, 1, 0);

    ui->placeholder_hint = _create_label(ui->placeholder, "",
                                         &lv_font_montserrat_12,
                                         CAMERA_UI_COLOR_MUTED);
    lv_obj_set_width(ui->placeholder_hint, CAMERA_UI_PREVIEW_WIDTH_PX);
    lv_obj_set_pos(ui->placeholder_hint, 0, 154);
    lv_obj_set_style_text_align(ui->placeholder_hint, LV_TEXT_ALIGN_CENTER, 0);
}

static void _create_preview(camera_ui_t *ui)
{
    lv_obj_t *viewport = _create_box(ui->root,
                                     CAMERA_UI_PREVIEW_X_PX,
                                     CAMERA_UI_PREVIEW_Y_PX,
                                     CAMERA_UI_PREVIEW_WIDTH_PX,
                                     CAMERA_UI_PREVIEW_HEIGHT_PX,
                                     CAMERA_UI_COLOR_VIEWPORT,
                                     LV_OPA_COVER, 18);
    _set_border(viewport, CAMERA_UI_COLOR_BORDER, 1);
    lv_obj_set_style_clip_corner(viewport, true, 0);

    /* 预览图层在最下方；占位层、准星和角标依次覆盖在它上面。 */
    ui->preview_surface = _create_box(viewport, 0, 0,
                                      CAMERA_UI_PREVIEW_WIDTH_PX,
                                      CAMERA_UI_PREVIEW_HEIGHT_PX,
                                      CAMERA_UI_COLOR_VIEWPORT,
                                      LV_OPA_TRANSP, 18);
    lv_obj_set_style_clip_corner(ui->preview_surface, true, 0);

    _create_placeholder(ui);
    _create_reticle(viewport);
    _create_corner_marks(viewport);

    /* 手部框叠在预览图上、取景辅助线下方；初始隐藏，检测到手后显示。 */
    ui->detection_box = _create_box(ui->preview_surface, 0, 0, 1, 1,
                                    CAMERA_UI_COLOR_ACCENT,
                                    LV_OPA_TRANSP, 8);
    _set_border(ui->detection_box, CAMERA_UI_COLOR_ACCENT, 2);
    lv_obj_add_flag(ui->detection_box, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 识别结果卡 ---- */
static void _create_gesture_card(camera_ui_t *ui)
{
    lv_obj_t *card;
    lv_obj_t *caption;
    lv_obj_t *conf_caption;
    lv_obj_t *track;

    card = _create_box(ui->root, CAMERA_UI_MARGIN_PX,
                       CAMERA_UI_GESTURE_Y_PX,
                       CAMERA_UI_WIDTH_PX - (CAMERA_UI_MARGIN_PX * 2),
                       CAMERA_UI_GESTURE_HEIGHT_PX,
                       CAMERA_UI_COLOR_SURFACE, LV_OPA_COVER, 20);
    _set_border(card, CAMERA_UI_COLOR_BORDER, 1);

    caption = _create_label(card, "GESTURE", &lv_font_montserrat_12,
                            CAMERA_UI_COLOR_MUTED);
    lv_obj_set_pos(caption, 16, 10);
    lv_obj_set_style_text_letter_space(caption, 1, 0);

    conf_caption = _create_label(card, "CONFIDENCE", &lv_font_montserrat_12,
                                 CAMERA_UI_COLOR_MUTED);
    lv_obj_set_width(conf_caption, 90);
    lv_obj_set_pos(conf_caption, 190, 10);
    lv_obj_set_style_text_align(conf_caption, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_letter_space(conf_caption, 1, 0);

    ui->gesture_name = _create_label(card, "NO HAND",
                                     &lv_font_montserrat_22,
                                     CAMERA_UI_COLOR_MUTED);
    lv_obj_set_width(ui->gesture_name, 168);
    lv_obj_set_pos(ui->gesture_name, 16, 35);
    lv_label_set_long_mode(ui->gesture_name, LV_LABEL_LONG_CLIP);

    ui->gesture_percent = _create_label(card, "--",
                                        &lv_font_montserrat_32,
                                        CAMERA_UI_COLOR_MUTED);
    lv_obj_set_width(ui->gesture_percent, 90);
    lv_obj_set_pos(ui->gesture_percent, 190, 29);
    lv_obj_set_style_text_align(ui->gesture_percent, LV_TEXT_ALIGN_RIGHT, 0);

    track = _create_box(card, 16, 72, CAMERA_UI_GESTURE_BAR_W_PX, 5,
                        CAMERA_UI_COLOR_TRACK, LV_OPA_COVER, LV_RADIUS_CIRCLE);
    ui->gesture_fill = _create_box(track, 0, 0, 0, 5,
                                   CAMERA_UI_COLOR_ACCENT, LV_OPA_COVER,
                                   LV_RADIUS_CIRCLE);
}

/* ---- 底部遥测卡：三列（首列略宽以容纳 HAND SCORE），两条细竖线分隔 ---- */
static void _create_metrics_card(camera_ui_t *ui)
{
    static const char *const captions[3] = {
        "HAND SCORE", "OFFSET X", "OFFSET Y",
    };
    static const lv_coord_t column_x[3] = {0, 105, 201};
    static const lv_coord_t column_w[3] = {104, 95, 95};
    lv_obj_t *card;
    lv_obj_t **values[3] = {
        &ui->hand_value, &ui->offset_x_value, &ui->offset_y_value,
    };

    card = _create_box(ui->root, CAMERA_UI_MARGIN_PX,
                       CAMERA_UI_METRICS_Y_PX,
                       CAMERA_UI_WIDTH_PX - (CAMERA_UI_MARGIN_PX * 2),
                       CAMERA_UI_METRICS_HEIGHT_PX,
                       CAMERA_UI_COLOR_SURFACE, LV_OPA_COVER, 18);
    _set_border(card, CAMERA_UI_COLOR_BORDER, 1);

    for (int col = 0; col < 3; ++col) {
        lv_obj_t *caption = _create_label(card, captions[col],
                                          &lv_font_montserrat_12,
                                          CAMERA_UI_COLOR_MUTED);

        lv_obj_set_width(caption, column_w[col]);
        lv_obj_set_pos(caption, column_x[col], 10);
        lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_letter_space(caption, 1, 0);

        *values[col] = _create_label(card, "--", &lv_font_montserrat_22,
                                     CAMERA_UI_COLOR_MUTED);
        lv_obj_set_width(*values[col], column_w[col]);
        lv_obj_set_pos(*values[col], column_x[col], 29);
        lv_obj_set_style_text_align(*values[col], LV_TEXT_ALIGN_CENTER, 0);
    }

    _create_box(card, 104, 14, 1, 38, CAMERA_UI_COLOR_DIVIDER, LV_OPA_COVER, 0);
    _create_box(card, 200, 14, 1, 38, CAMERA_UI_COLOR_DIVIDER, LV_OPA_COVER, 0);
}

/* ---- 文本/数值更新：集中处理缓存和配色 ---- */
static void _apply_gesture_view(camera_ui_t *ui, bool hand_found,
                                const char *display_name, bool active,
                                int percent, int hand_percent,
                                bool has_offset, int offset_x, int offset_y)
{
    char percent_text[8];
    char hand_text[8];
    char offset_x_text[12];
    char offset_y_text[12];
    const lv_font_t *name_font;
    uint32_t name_color;
    uint32_t percent_color;
    uint32_t fill_color;
    uint32_t metric_color;
    lv_coord_t fill_width;
    int name_font_size;

    if (!hand_found) {
        name_color = CAMERA_UI_COLOR_MUTED;
        percent_color = CAMERA_UI_COLOR_MUTED;
        fill_color = CAMERA_UI_COLOR_INACTIVE_BAR;
        metric_color = CAMERA_UI_COLOR_MUTED;
    } else if (active) {
        name_color = CAMERA_UI_COLOR_TEXT;
        percent_color = CAMERA_UI_COLOR_ACCENT;
        fill_color = CAMERA_UI_COLOR_ACCENT;
        metric_color = CAMERA_UI_COLOR_TEXT;
    } else {
        name_color = CAMERA_UI_COLOR_TEXT_SOFT;
        percent_color = CAMERA_UI_COLOR_TEXT_SOFT;
        fill_color = CAMERA_UI_COLOR_INACTIVE_BAR;
        metric_color = CAMERA_UI_COLOR_TEXT_SOFT;
    }

    /* 短手势名用 32 号做主视觉；no gesture 等长名称降到 22 号避免挤压。 */
    name_font_size = (hand_found && strlen(display_name) <= 6) ? 32 : 22;
    name_font = (name_font_size == 32) ? &lv_font_montserrat_32
                                       : &lv_font_montserrat_22;

    if ((ui->shown_name_font != name_font_size) ||
        (ui->shown_name_color != name_color)) {
        lv_obj_set_style_text_font(ui->gesture_name, name_font, 0);
        lv_obj_set_style_text_color(ui->gesture_name, lv_color_hex(name_color), 0);
        lv_obj_set_y(ui->gesture_name, (name_font_size == 32) ? 29 : 35);
        ui->shown_name_font = name_font_size;
        ui->shown_name_color = name_color;
    }
    _set_text_if_changed(ui->gesture_name, ui->shown_name,
                         sizeof(ui->shown_name), display_name);

    if (percent < 0) {
        snprintf(percent_text, sizeof(percent_text), "--");
        fill_width = 0;
    } else {
        snprintf(percent_text, sizeof(percent_text), "%d%%", percent);
        fill_width = (lv_coord_t)((CAMERA_UI_GESTURE_BAR_W_PX * percent + 50) / 100);
    }
    if (ui->shown_percent_color != percent_color) {
        lv_obj_set_style_text_color(ui->gesture_percent,
                                    lv_color_hex(percent_color), 0);
        ui->shown_percent_color = percent_color;
    }
    _set_text_if_changed(ui->gesture_percent, ui->shown_percent,
                         sizeof(ui->shown_percent), percent_text);

    if (ui->shown_fill_color != fill_color) {
        lv_obj_set_style_bg_color(ui->gesture_fill, lv_color_hex(fill_color), 0);
        ui->shown_fill_color = fill_color;
    }
    if (ui->shown_fill_width != (int)fill_width) {
        lv_obj_set_width(ui->gesture_fill, fill_width);
        ui->shown_fill_width = (int)fill_width;
    }

    if (ui->shown_metric_color != metric_color) {
        lv_obj_set_style_text_color(ui->hand_value,
                                    lv_color_hex(metric_color), 0);
        lv_obj_set_style_text_color(ui->offset_x_value,
                                    lv_color_hex(metric_color), 0);
        lv_obj_set_style_text_color(ui->offset_y_value,
                                    lv_color_hex(metric_color), 0);
        ui->shown_metric_color = metric_color;
    }

    if (hand_percent < 0) {
        snprintf(hand_text, sizeof(hand_text), "--");
    } else {
        snprintf(hand_text, sizeof(hand_text), "%d%%", hand_percent);
    }
    if (has_offset && hand_found) {
        if (offset_x > 0) {
            snprintf(offset_x_text, sizeof(offset_x_text), "+%d px", offset_x);
        } else if (offset_x < 0) {
            snprintf(offset_x_text, sizeof(offset_x_text), "-%d px", -offset_x);
        } else {
            snprintf(offset_x_text, sizeof(offset_x_text), "0 px");
        }
        if (offset_y > 0) {
            snprintf(offset_y_text, sizeof(offset_y_text), "+%d px", offset_y);
        } else if (offset_y < 0) {
            snprintf(offset_y_text, sizeof(offset_y_text), "-%d px", -offset_y);
        } else {
            snprintf(offset_y_text, sizeof(offset_y_text), "0 px");
        }
    } else {
        snprintf(offset_x_text, sizeof(offset_x_text), "--");
        snprintf(offset_y_text, sizeof(offset_y_text), "--");
    }
    _set_text_if_changed(ui->hand_value, ui->shown_hand,
                         sizeof(ui->shown_hand), hand_text);
    _set_text_if_changed(ui->offset_x_value, ui->shown_offset_x,
                         sizeof(ui->shown_offset_x), offset_x_text);
    _set_text_if_changed(ui->offset_y_value, ui->shown_offset_y,
                         sizeof(ui->shown_offset_y), offset_y_text);
}

static void _set_idle_view(camera_ui_t *ui, const char *title)
{
    _apply_gesture_view(ui, false, title, false, -1, -1, false, 0, 0);
}

static bool _equals_ignore_case(const char *a, const char *b)
{
    while ((*a != '\0') && (*b != '\0')) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        ++a;
        ++b;
    }
    return (*a == '\0') && (*b == '\0');
}

static bool _is_actionable_gesture(const char *name)
{
    return !_equals_ignore_case(name, "no_hand") &&
           !_equals_ignore_case(name, "no_gesture") &&
           !_equals_ignore_case(name, "unknown");
}

static void _format_display_name(char *out, size_t out_size, const char *name)
{
    size_t i = 0;

    if ((name == NULL) || (*name == '\0')) {
        name = "unknown";
    }
    while ((name[i] != '\0') && (i + 1u < out_size)) {
        const unsigned char c = (unsigned char)name[i];
        out[i] = (c == '_') ? ' ' : (char)toupper(c);
        ++i;
    }
    out[i] = '\0';
}

static int _percent_from_unit(float value)
{
    int percent = (int)(value * 100.0f + 0.5f);

    if (percent < 0) {
        return 0;
    }
    if (percent > 100) {
        return 100;
    }
    return percent;
}

/* ---- 构建 ---- */
static void _build(camera_ui_t *ui, lv_obj_t *parent)
{
    ui->root = _create_box(parent, 0, 0, CAMERA_UI_WIDTH_PX,
                           CAMERA_UI_HEIGHT_PX,
                           CAMERA_UI_COLOR_BG_TOP, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_color(ui->root,
                                   lv_color_hex(CAMERA_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_grad_dir(ui->root, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_color(parent, lv_color_hex(CAMERA_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    lv_obj_clear_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    _create_header(ui);
    _create_preview(ui);
    _create_gesture_card(ui);
    _create_metrics_card(ui);

    ui->shown_name_font = -1;
    ui->shown_name_color = 0xFFFFFFFFu;
    ui->shown_percent_color = 0xFFFFFFFFu;
    ui->shown_fill_color = 0xFFFFFFFFu;
    ui->shown_metric_color = 0xFFFFFFFFu;
    ui->shown_fill_width = -1;
    ui->shown_name[0] = '\0';
    ui->shown_percent[0] = '\0';
    ui->shown_hand[0] = '\0';
    ui->shown_offset_x[0] = '\0';
    ui->shown_offset_y[0] = '\0';

    lv_obj_update_layout(ui->root);
}

camera_ui_t *camera_ui_create(lv_obj_t *parent)
{
    if ((parent == NULL) || (s_camera_ui.root != NULL)) {
        return NULL;
    }

    _build(&s_camera_ui, parent);
    return &s_camera_ui;
}

bool camera_ui_set_state(camera_ui_t *ui, camera_ui_state_t state)
{
    if ((ui == NULL) || (ui->root == NULL) || (ui->placeholder == NULL) ||
        ((size_t)state >= (sizeof(s_state_styles) / sizeof(s_state_styles[0])))) {
        return false;
    }

    const camera_ui_state_style_t *style = &s_state_styles[state];

    lv_label_set_text(ui->status_label, style->status);
    lv_obj_set_style_text_color(ui->status_label,
                                lv_color_hex(style->state_color), 0);
    /* 状态词长短不同（LIVE / OFFLINE）：让圆点+文字整体在胶囊内水平居中。 */
    lv_obj_update_layout(ui->status_chip);
    {
        const lv_coord_t label_width = lv_obj_get_width(ui->status_label);
        const lv_coord_t group_width = 6 + 9 + label_width;
        const lv_coord_t start_x = (88 - group_width) / 2;
        lv_obj_set_x(ui->status_dot, start_x);
        lv_obj_set_x(ui->status_label, start_x + 6 + 9);
    }
    lv_obj_set_style_bg_color(ui->status_dot,
                              lv_color_hex(style->state_color), 0);
    lv_obj_set_style_bg_color(ui->status_chip,
                              lv_color_hex(style->chip_bg), 0);
    lv_obj_set_style_border_color(ui->status_chip,
                                  lv_color_hex(style->chip_border), 0);

    lv_label_set_text(ui->placeholder_icon, style->placeholder_symbol);
    lv_obj_set_style_text_color(ui->placeholder_icon,
                                lv_color_hex(style->state_color), 0);
    lv_label_set_text(ui->placeholder_title, style->placeholder_title);
    lv_obj_set_style_text_color(ui->placeholder_title,
                                lv_color_hex(style->state_color), 0);
    lv_label_set_text(ui->placeholder_hint, style->placeholder_hint);

    if (style->show_slash) {
        lv_obj_clear_flag(ui->placeholder_slash, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ui->placeholder_slash, LV_OBJ_FLAG_HIDDEN);
    }

    if (style->show_placeholder) {
        lv_obj_clear_flag(ui->placeholder, LV_OBJ_FLAG_HIDDEN);
        _set_idle_view(ui, "NO SIGNAL");
    } else {
        lv_obj_add_flag(ui->placeholder, LV_OBJ_FLAG_HIDDEN);
        _set_idle_view(ui, "NO HAND");
    }
    if (ui->preview_image != NULL) {
        if (style->show_placeholder) {
            lv_obj_add_flag(ui->preview_image, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(ui->preview_image, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (ui->detection_box != NULL) {
        lv_obj_add_flag(ui->detection_box, LV_OBJ_FLAG_HIDDEN);
    }

    return true;
}

bool camera_ui_set_preview_frame(camera_ui_t *ui, const uint16_t *pixels,
                                 uint16_t width, uint16_t height)
{
    lv_img_dsc_t *descriptor;
    lv_coord_t x;
    lv_coord_t y;

    if ((ui == NULL) || (ui->root == NULL) || (pixels == NULL) ||
        (width == 0) || (height == 0) || (width > 2047) || (height > 2047)) {
        return false;
    }

    descriptor = &ui->preview_descriptor;
    descriptor->header.always_zero = 0;
    descriptor->header.reserved = 0;
    descriptor->header.w = width;
    descriptor->header.h = height;
    descriptor->header.cf = LV_IMG_CF_TRUE_COLOR;
    descriptor->data_size = (uint32_t)width * height * 2U;
    descriptor->data = (const uint8_t *)pixels;

    x = (CAMERA_UI_PREVIEW_WIDTH_PX - (lv_coord_t)width) / 2;
    y = (CAMERA_UI_PREVIEW_HEIGHT_PX - (lv_coord_t)height) / 2;

    if (ui->preview_image == NULL) {
        lv_obj_t *image = lv_img_create(ui->preview_surface);

        lv_obj_remove_style_all(image);
        lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_img_set_src(image, descriptor);
        if (!lv_obj_has_flag(ui->placeholder, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(image, LV_OBJ_FLAG_HIDDEN);
        }
        ui->preview_image = image;
        if (ui->detection_box != NULL) {
            lv_obj_move_foreground(ui->detection_box);
        }
    }

    lv_obj_set_size(ui->preview_image, width, height);
    lv_obj_set_pos(ui->preview_image, x, y);
    lv_obj_invalidate(ui->preview_image);
    return true;
}

bool camera_ui_set_gesture_result(camera_ui_t *ui,
                                  const camera_ui_gesture_result_t *result)
{
    if ((ui == NULL) || (ui->root == NULL) || (result == NULL)) {
        return false;
    }

    if (!result->hand_found) {
        _set_idle_view(ui, "NO HAND");
        if (ui->detection_box != NULL) {
            lv_obj_add_flag(ui->detection_box, LV_OBJ_FLAG_HIDDEN);
        }
        return true;
    }

    char display_name[24];
    const char *name = (result->gesture_name != NULL) ? result->gesture_name
                                                       : "unknown";
    const bool active = _is_actionable_gesture(name);
    const int percent = _percent_from_unit(result->score);
    const int hand_percent = _percent_from_unit(result->hand_score);
    const bool has_box = (result->box_w > 0) && (result->box_h > 0);
    int offset_x = 0;
    int offset_y = 0;

    _format_display_name(display_name, sizeof(display_name), name);

    if (has_box) {
        /* 与 UART 上报口径一致：框中心相对画面目标中心 (160,120) 的偏差。 */
        offset_x = (int)result->box_x + ((int)result->box_w / 2) - 160;
        offset_y = (int)result->box_y + ((int)result->box_h / 2) - 120;
    }

    _apply_gesture_view(ui, true, display_name, active, percent, hand_percent,
                        has_box, offset_x, offset_y);

    if (ui->detection_box != NULL) {
        if (!has_box) {
            lv_obj_add_flag(ui->detection_box, LV_OBJ_FLAG_HIDDEN);
        } else {
            /* 320x240 预览图居中放入 296x222 取景窗口，偏移为 (-12,-9)。 */
            const lv_coord_t frame_offset_x =
                (CAMERA_UI_PREVIEW_WIDTH_PX - 320) / 2;
            const lv_coord_t frame_offset_y =
                (CAMERA_UI_PREVIEW_HEIGHT_PX - 240) / 2;

            lv_obj_set_pos(ui->detection_box, frame_offset_x + result->box_x,
                           frame_offset_y + result->box_y);
            lv_obj_set_size(ui->detection_box, result->box_w, result->box_h);
            lv_obj_move_foreground(ui->detection_box);
            lv_obj_clear_flag(ui->detection_box, LV_OBJ_FLAG_HIDDEN);
        }
    }
    return true;
}

lv_obj_t *camera_ui_get_preview_surface(camera_ui_t *ui)
{
    if ((ui == NULL) || (ui->root == NULL)) {
        return NULL;
    }

    return ui->preview_surface;
}
