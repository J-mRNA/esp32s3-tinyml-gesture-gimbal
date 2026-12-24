/**
 * @file camera_ui.c
 * @brief 320x480 摄像头预览界面实现（LVGL 8.4，纯视图层）。
 */

#include "camera_ui.h"

#include <stddef.h>

/* ---- 颜色与布局：界面内部的视觉规格 ---- */
#define CAMERA_UI_COLOR_BG             0x070B12u
#define CAMERA_UI_COLOR_VIEWPORT       0x0B121Du
#define CAMERA_UI_COLOR_DECK           0x0E1724u
#define CAMERA_UI_COLOR_SUBTLE         0x1B2938u
#define CAMERA_UI_COLOR_BORDER         0x223145u
#define CAMERA_UI_COLOR_TEXT           0xF2F6FAu
#define CAMERA_UI_COLOR_TEXT_SOFT      0xA9BDD0u
#define CAMERA_UI_COLOR_MUTED          0x8294A8u
#define CAMERA_UI_COLOR_ACCENT         0x58E3CDu
#define CAMERA_UI_COLOR_ACCENT_BG      0x12362Fu
#define CAMERA_UI_COLOR_ACCENT_BORDER  0x1D5A51u
#define CAMERA_UI_COLOR_AMBER          0xFFB65Cu
#define CAMERA_UI_COLOR_ERROR          0xFF6B72u
#define CAMERA_UI_COLOR_ICON           0x98ADBFu
#define CAMERA_UI_COLOR_ICON_BG        0x162332u
#define CAMERA_UI_COLOR_ICON_BORDER    0x2B4055u
#define CAMERA_UI_COLOR_ICON_BUTTON    0xA9BDD0u

#define CAMERA_UI_WIDTH_PX             320
#define CAMERA_UI_HEIGHT_PX            480
#define CAMERA_UI_MARGIN_PX            12
#define CAMERA_UI_PREVIEW_X_PX         12
#define CAMERA_UI_PREVIEW_Y_PX         68
#define CAMERA_UI_PREVIEW_WIDTH_PX     296
#define CAMERA_UI_PREVIEW_HEIGHT_PX    222
#define CAMERA_UI_STATUS_Y_PX          304
#define CAMERA_UI_DECK_Y_PX            342
#define CAMERA_UI_DECK_HEIGHT_PX       126

#if LV_COLOR_DEPTH != 16
#error "The camera preview frame path expects LV_COLOR_DEPTH == 16 (RGB565)."
#endif

/* ---- 仅供 camera_ui 模块内部使用的对象关系 ---- */
struct camera_ui {
    lv_obj_t *root;
    lv_obj_t *preview_surface;
    lv_obj_t *preview_image;
    lv_obj_t *detection_box;
    lv_img_dsc_t preview_descriptor;
    lv_obj_t *status_dot;
    lv_obj_t *status_label;
    lv_obj_t *connection_label;
    lv_obj_t *placeholder;
    lv_obj_t *placeholder_title;
    lv_obj_t *placeholder_hint;
};

static camera_ui_t s_camera_ui;

/* LVGL line 保存的是指针而不是点坐标副本，因此使用静态存储。 */
static const lv_point_t s_offline_slash_points[] = {
    {0, 48},
    {52, 0},
};

typedef struct {
    const char *status;
    const char *connection;
    const char *placeholder_title;
    const char *placeholder_hint;
    uint32_t color;
    bool show_placeholder;
} camera_ui_state_style_t;

/* 状态外观集中在一张表里，camera_ui_set_state() 不再散落条件分支。 */
static const camera_ui_state_style_t s_state_styles[] = {
    [CAMERA_UI_STATE_OFFLINE] = {
        "OFFLINE", "Not connected", "NO CAMERA DETECTED",
        "Preview will appear here when connected",
        CAMERA_UI_COLOR_AMBER, true,
    },
    [CAMERA_UI_STATE_READY] = {
        "LIVE", "Camera ready", "", "",
        CAMERA_UI_COLOR_ACCENT, false,
    },
    [CAMERA_UI_STATE_ERROR] = {
        "ERROR", "Check camera", "CAMERA ERROR",
        "Check the camera connection",
        CAMERA_UI_COLOR_ERROR, true,
    },
};

/* ---- 小型控件工具，集中在这里是为了避免每个控件重复设置同样的样式 ---- */
static lv_obj_t *_create_box(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                             lv_coord_t width, lv_coord_t height,
                             lv_color_t background, lv_opa_t background_opacity,
                             lv_coord_t radius)
{
    lv_obj_t *box = lv_obj_create(parent);

    lv_obj_remove_style_all(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, width, height);
    lv_obj_set_style_bg_color(box, background, 0);
    lv_obj_set_style_bg_opa(box, background_opacity, 0);
    lv_obj_set_style_radius(box, radius, 0);
    lv_obj_set_style_pad_all(box, 0, 0);

    return box;
}

static void _set_border(lv_obj_t *object, lv_color_t color, lv_coord_t width)
{
    lv_obj_set_style_border_color(object, color, 0);
    lv_obj_set_style_border_width(object, width, 0);
    lv_obj_set_style_border_opa(object, LV_OPA_COVER, 0);
}

static lv_obj_t *_create_label(lv_obj_t *parent, const char *text,
                               const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);

    lv_obj_remove_style_all(label);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_set_style_text_opa(label, LV_OPA_COVER, 0);
    lv_label_set_text(label, text);

    return label;
}

static void _create_corner_marks(lv_obj_t *viewport)
{
    const lv_coord_t inset = 14;
    const lv_coord_t length = 24;
    const lv_coord_t thickness = 2;
    const lv_coord_t right = CAMERA_UI_PREVIEW_WIDTH_PX - inset - length;
    const lv_coord_t bottom = CAMERA_UI_PREVIEW_HEIGHT_PX - inset - length;
    const lv_coord_t far_x = CAMERA_UI_PREVIEW_WIDTH_PX - inset - thickness;
    lv_color_t color = lv_color_hex(CAMERA_UI_COLOR_ACCENT);

    /* 四个取景角标，每个角由一横一竖两条细条组成。 */
    _create_box(viewport, inset, inset, length, thickness, color, LV_OPA_70, 0);
    _create_box(viewport, inset, inset, thickness, length, color, LV_OPA_70, 0);
    _create_box(viewport, right, inset, length, thickness, color, LV_OPA_70, 0);
    _create_box(viewport, far_x, inset, thickness, length, color, LV_OPA_70, 0);
    _create_box(viewport, inset, bottom, length, thickness, color, LV_OPA_70, 0);
    _create_box(viewport, inset, bottom, thickness, length, color, LV_OPA_70, 0);
    _create_box(viewport, right, bottom, length, thickness, color, LV_OPA_70, 0);
    _create_box(viewport, far_x, bottom, thickness, length, color, LV_OPA_70, 0);
}

static void _create_guidelines(lv_obj_t *viewport)
{
    const lv_coord_t inset = 24;
    const lv_coord_t thickness = 1;
    const lv_coord_t first_x = CAMERA_UI_PREVIEW_WIDTH_PX / 3;
    const lv_coord_t second_x = (CAMERA_UI_PREVIEW_WIDTH_PX * 2) / 3;
    const lv_coord_t first_y = CAMERA_UI_PREVIEW_HEIGHT_PX / 3;
    const lv_coord_t second_y = (CAMERA_UI_PREVIEW_HEIGHT_PX * 2) / 3;
    const lv_coord_t grid_width = CAMERA_UI_PREVIEW_WIDTH_PX - (inset * 2);
    const lv_coord_t grid_height = CAMERA_UI_PREVIEW_HEIGHT_PX - (inset * 2);
    lv_color_t color = lv_color_hex(CAMERA_UI_COLOR_TEXT_SOFT);
    lv_opa_t opacity = LV_OPA_10;

    _create_box(viewport, first_x, inset, thickness, grid_height,
                color, opacity, 0);
    _create_box(viewport, second_x, inset, thickness, grid_height,
                color, opacity, 0);
    _create_box(viewport, inset, first_y, grid_width, thickness,
                color, opacity, 0);
    _create_box(viewport, inset, second_y, grid_width, thickness,
                color, opacity, 0);
}

static void _create_placeholder(camera_ui_t *ui)
{
    const lv_coord_t icon_size = 96;
    lv_obj_t *icon_disc;
    lv_obj_t *icon;
    lv_obj_t *slash;

    ui->placeholder = _create_box(ui->preview_surface, 0, 0,
                                  CAMERA_UI_PREVIEW_WIDTH_PX,
                                  CAMERA_UI_PREVIEW_HEIGHT_PX,
                                  lv_color_hex(CAMERA_UI_COLOR_VIEWPORT),
                                  LV_OPA_TRANSP, 0);

    icon_disc = _create_box(ui->placeholder,
                            (CAMERA_UI_PREVIEW_WIDTH_PX - icon_size) / 2, 40,
                            icon_size, icon_size,
                            lv_color_hex(CAMERA_UI_COLOR_ICON_BG),
                            LV_OPA_COVER, LV_RADIUS_CIRCLE);
    _set_border(icon_disc, lv_color_hex(CAMERA_UI_COLOR_ICON_BORDER), 1);

    icon = _create_label(icon_disc, LV_SYMBOL_VIDEO, &lv_font_montserrat_32,
                         lv_color_hex(CAMERA_UI_COLOR_ICON));
    lv_obj_center(icon);

    slash = lv_line_create(ui->placeholder);
    lv_obj_remove_style_all(slash);
    lv_line_set_points(slash, s_offline_slash_points, 2);
    lv_obj_set_pos(slash, 122, 64);
    lv_obj_set_style_line_width(slash, 4, 0);
    lv_obj_set_style_line_color(slash, lv_color_hex(CAMERA_UI_COLOR_AMBER), 0);
    lv_obj_set_style_line_opa(slash, LV_OPA_COVER, 0);
    lv_obj_set_style_line_rounded(slash, true, 0);

    ui->placeholder_title = _create_label(ui->placeholder, "",
                                          &lv_font_montserrat_16,
                                          lv_color_hex(CAMERA_UI_COLOR_TEXT));
    lv_obj_set_width(ui->placeholder_title, CAMERA_UI_PREVIEW_WIDTH_PX);
    lv_obj_set_pos(ui->placeholder_title, 0, 148);
    lv_obj_set_style_text_align(ui->placeholder_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_letter_space(ui->placeholder_title, 1, 0);

    ui->placeholder_hint = _create_label(ui->placeholder, "",
                                         &lv_font_montserrat_12,
                                         lv_color_hex(CAMERA_UI_COLOR_MUTED));
    lv_obj_set_width(ui->placeholder_hint, CAMERA_UI_PREVIEW_WIDTH_PX - 16);
    lv_obj_set_pos(ui->placeholder_hint, 8, 171);
    lv_obj_set_style_text_align(ui->placeholder_hint, LV_TEXT_ALIGN_CENTER, 0);
}

static void _create_header(camera_ui_t *ui)
{
    lv_obj_t *brand_tile;
    lv_obj_t *brand_icon;
    lv_obj_t *title;
    lv_obj_t *subtitle;
    lv_obj_t *status_chip;

    brand_tile = _create_box(ui->root, 16, 12, 32, 32,
                             lv_color_hex(CAMERA_UI_COLOR_ACCENT_BG),
                             LV_OPA_COVER, 9);
    _set_border(brand_tile, lv_color_hex(CAMERA_UI_COLOR_ACCENT_BORDER), 1);
    brand_icon = _create_label(brand_tile, LV_SYMBOL_VIDEO,
                               &lv_font_montserrat_16,
                               lv_color_hex(CAMERA_UI_COLOR_ACCENT));
    lv_obj_center(brand_icon);

    title = _create_label(ui->root, "Camera", &lv_font_montserrat_22,
                          lv_color_hex(CAMERA_UI_COLOR_TEXT));
    lv_obj_set_pos(title, 58, 4);

    subtitle = _create_label(ui->root, "PREVIEW", &lv_font_montserrat_12,
                             lv_color_hex(CAMERA_UI_COLOR_MUTED));
    lv_obj_set_pos(subtitle, 59, 33);
    lv_obj_set_style_text_letter_space(subtitle, 2, 0);

    status_chip = _create_box(ui->root, 206, 10, 98, 30,
                              lv_color_hex(CAMERA_UI_COLOR_ICON_BG),
                              LV_OPA_COVER, 15);
    _set_border(status_chip, lv_color_hex(CAMERA_UI_COLOR_ICON_BORDER), 1);

    ui->status_dot = _create_box(status_chip, 12, 11, 8, 8,
                                 lv_color_hex(CAMERA_UI_COLOR_AMBER),
                                 LV_OPA_COVER, LV_RADIUS_CIRCLE);

    ui->status_label = _create_label(status_chip, "OFFLINE",
                                     &lv_font_montserrat_12,
                                     lv_color_hex(CAMERA_UI_COLOR_AMBER));
    lv_obj_set_pos(ui->status_label, 26, 7);
    lv_obj_set_style_text_letter_space(ui->status_label, 1, 0);

    _create_box(ui->root, 16, 55, CAMERA_UI_WIDTH_PX - 32, 1,
                lv_color_hex(CAMERA_UI_COLOR_SUBTLE), LV_OPA_COVER, 0);
}

static void _create_preview(camera_ui_t *ui)
{
    lv_obj_t *viewport = _create_box(ui->root,
                                     CAMERA_UI_PREVIEW_X_PX,
                                     CAMERA_UI_PREVIEW_Y_PX,
                                     CAMERA_UI_PREVIEW_WIDTH_PX,
                                     CAMERA_UI_PREVIEW_HEIGHT_PX,
                                     lv_color_hex(CAMERA_UI_COLOR_VIEWPORT),
                                     LV_OPA_COVER, 18);
    _set_border(viewport, lv_color_hex(CAMERA_UI_COLOR_BORDER), 1);
    lv_obj_set_style_clip_corner(viewport, true, 0);

    /* 预览图层在最下方，取景辅助线固定覆盖在上方。 */
    ui->preview_surface = _create_box(viewport, 0, 0,
                                      CAMERA_UI_PREVIEW_WIDTH_PX,
                                      CAMERA_UI_PREVIEW_HEIGHT_PX,
                                      lv_color_hex(CAMERA_UI_COLOR_VIEWPORT),
                                      LV_OPA_TRANSP, 18);
    lv_obj_set_style_clip_corner(ui->preview_surface, true, 0);

    _create_guidelines(viewport);
    _create_corner_marks(viewport);
    _create_placeholder(ui);

    /* 手部框叠在预览图上、取景辅助线下方；初始隐藏，检测到手后显示。 */
    ui->detection_box = _create_box(ui->preview_surface, 0, 0, 1, 1,
                                    lv_color_hex(CAMERA_UI_COLOR_ACCENT),
                                    LV_OPA_TRANSP, 6);
    _set_border(ui->detection_box, lv_color_hex(CAMERA_UI_COLOR_ACCENT), 2);
    lv_obj_add_flag(ui->detection_box, LV_OBJ_FLAG_HIDDEN);
}

static void _create_status_row(camera_ui_t *ui)
{
    lv_obj_t *caption = _create_label(ui->root, "AI GESTURE",
                                      &lv_font_montserrat_12,
                                      lv_color_hex(CAMERA_UI_COLOR_MUTED));
    lv_obj_set_pos(caption, 18, CAMERA_UI_STATUS_Y_PX);
    lv_obj_set_style_text_letter_space(caption, 1, 0);

    ui->connection_label = _create_label(ui->root, "Not connected",
                                         &lv_font_montserrat_12,
                                         lv_color_hex(CAMERA_UI_COLOR_AMBER));
    lv_obj_set_width(ui->connection_label, 170);
    lv_obj_set_pos(ui->connection_label, 132, CAMERA_UI_STATUS_Y_PX);
    lv_obj_set_style_text_align(ui->connection_label, LV_TEXT_ALIGN_RIGHT, 0);
}

static lv_obj_t *_create_icon_button(lv_obj_t *parent, lv_coord_t x,
                                     lv_coord_t y, const char *symbol)
{
    const lv_coord_t size = 50;
    lv_obj_t *button = _create_box(parent, x, y, size, size,
                                   lv_color_hex(CAMERA_UI_COLOR_ICON_BG),
                                   LV_OPA_COVER, LV_RADIUS_CIRCLE);
    lv_obj_t *icon;

    _set_border(button, lv_color_hex(CAMERA_UI_COLOR_ICON_BORDER), 1);
    icon = _create_label(button, symbol, &lv_font_montserrat_22,
                         lv_color_hex(CAMERA_UI_COLOR_ICON_BUTTON));
    lv_obj_center(icon);

    return button;
}

static void _create_caption(lv_obj_t *deck, lv_coord_t center_x,
                            const char *text, lv_color_t color)
{
    const lv_coord_t width = 90;
    lv_obj_t *caption = _create_label(deck, text, &lv_font_montserrat_12, color);

    lv_obj_set_width(caption, width);
    lv_obj_set_pos(caption, center_x - (width / 2), 109);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
}

static void _create_controls(camera_ui_t *ui)
{
    const lv_coord_t deck_width = CAMERA_UI_WIDTH_PX - (CAMERA_UI_MARGIN_PX * 2);
    const lv_coord_t deck_center_x = deck_width / 2;
    const lv_coord_t shutter_size = 84;
    const lv_coord_t shutter_core_size = 66;
    const lv_coord_t shutter_x = deck_center_x - (shutter_size / 2);
    lv_obj_t *deck;
    lv_obj_t *shutter;

    deck = _create_box(ui->root, CAMERA_UI_MARGIN_PX, CAMERA_UI_DECK_Y_PX,
                       deck_width, CAMERA_UI_DECK_HEIGHT_PX,
                       lv_color_hex(CAMERA_UI_COLOR_DECK), LV_OPA_COVER, 24);
    _set_border(deck, lv_color_hex(CAMERA_UI_COLOR_BORDER), 1);

    _create_icon_button(deck, 34, 25, LV_SYMBOL_IMAGE);
    _create_icon_button(deck, deck_width - 34 - 50, 25, LV_SYMBOL_SETTINGS);

    shutter = _create_box(deck, shutter_x, 8, shutter_size, shutter_size,
                          lv_color_hex(CAMERA_UI_COLOR_ICON_BG),
                          LV_OPA_COVER, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_color(shutter, lv_color_hex(CAMERA_UI_COLOR_ACCENT), 0);
    lv_obj_set_style_border_width(shutter, 3, 0);
    lv_obj_set_style_border_opa(shutter, LV_OPA_COVER, 0);

    _create_box(shutter,
                (shutter_size - shutter_core_size) / 2,
                (shutter_size - shutter_core_size) / 2,
                shutter_core_size, shutter_core_size,
                lv_color_hex(CAMERA_UI_COLOR_ACCENT),
                LV_OPA_COVER, LV_RADIUS_CIRCLE);

    _create_caption(deck, 59, "Gallery",
                    lv_color_hex(CAMERA_UI_COLOR_MUTED));
    _create_caption(deck, deck_center_x, "Capture",
                    lv_color_hex(CAMERA_UI_COLOR_ACCENT));
    _create_caption(deck, deck_width - 59, "Settings",
                    lv_color_hex(CAMERA_UI_COLOR_MUTED));
}

static void _build(camera_ui_t *ui, lv_obj_t *parent)
{
    ui->root = _create_box(parent, 0, 0, CAMERA_UI_WIDTH_PX,
                           CAMERA_UI_HEIGHT_PX,
                           lv_color_hex(CAMERA_UI_COLOR_BG),
                           LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(parent, lv_color_hex(CAMERA_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    lv_obj_clear_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    _create_header(ui);
    _create_preview(ui);
    _create_status_row(ui);
    _create_controls(ui);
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
    lv_color_t state_color = lv_color_hex(style->color);

    lv_label_set_text(ui->status_label, style->status);
    lv_obj_set_style_text_color(ui->status_label, state_color, 0);
    lv_obj_set_style_bg_color(ui->status_dot, state_color, 0);
    lv_label_set_text(ui->connection_label, style->connection);
    lv_obj_set_style_text_color(ui->connection_label, state_color, 0);
    lv_label_set_text(ui->placeholder_title, style->placeholder_title);
    lv_label_set_text(ui->placeholder_hint, style->placeholder_hint);

    if (style->show_placeholder) {
        lv_obj_clear_flag(ui->placeholder, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ui->placeholder, LV_OBJ_FLAG_HIDDEN);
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
        lv_label_set_text(ui->connection_label, "No hand");
        lv_obj_set_style_text_color(ui->connection_label,
                                    lv_color_hex(CAMERA_UI_COLOR_TEXT_SOFT), 0);
        if (ui->detection_box != NULL) {
            lv_obj_add_flag(ui->detection_box, LV_OBJ_FLAG_HIDDEN);
        }
        return true;
    }

    const char *name = (result->gesture_name != NULL) ? result->gesture_name : "unknown";
    int score_percent = (int)(result->score * 100.0f + 0.5f);
    score_percent = (score_percent < 0) ? 0 : ((score_percent > 100) ? 100 : score_percent);
    lv_label_set_text_fmt(ui->connection_label, "%s %d%%", name, score_percent);
    lv_obj_set_style_text_color(ui->connection_label,
                                lv_color_hex(CAMERA_UI_COLOR_ACCENT), 0);

    if (ui->detection_box != NULL) {
        /* 320x240 预览图居中放入 296x222 取景窗口，偏移为 (-12,-9)。 */
        const lv_coord_t offset_x = (CAMERA_UI_PREVIEW_WIDTH_PX - 320) / 2;
        const lv_coord_t offset_y = (CAMERA_UI_PREVIEW_HEIGHT_PX - 240) / 2;
        lv_coord_t width = (result->box_w > 0) ? result->box_w : 1;
        lv_coord_t height = (result->box_h > 0) ? result->box_h : 1;
        lv_obj_set_pos(ui->detection_box, offset_x + result->box_x,
                       offset_y + result->box_y);
        lv_obj_set_size(ui->detection_box, width, height);
        lv_obj_move_foreground(ui->detection_box);
        lv_obj_clear_flag(ui->detection_box, LV_OBJ_FLAG_HIDDEN);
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
