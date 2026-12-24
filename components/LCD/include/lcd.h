// lcd.h
#ifndef LCD_H
#define LCD_H

#include <driver/gpio.h>
#include <driver/spi_master.h>
#include <esp_err.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>

/* 显示参数定义 */
#define DISPLAY_WIDTH  320
#define DISPLAY_HEIGHT 480

#define LCD_offset_x 0
#define LCD_offset_y 0

/*
 * GPIO 分配：按 Freenove FNK0085 官方 Cam Pin 表，摄像头占用
 * 3..18 中的多根线（含 GPIO11、GPIO12 数据线），TFT 必须避开。
 */
#define SPI_CLOCK      GPIO_NUM_14  /* TFT SCK，不变 */
#define SPI_MOSI       GPIO_NUM_41  /* TFT SDI/MOSI（避开 CAM_Y2=GPIO11） */
#define SPI_CS         GPIO_NUM_42  /* TFT CS（避开 CAM_Y6=GPIO12） */
#define TFT_DC         GPIO_NUM_21  /* TFT DC/RS，由 GPIO17 改接 */
#define TFT_RESET      GPIO_NUM_19  /* TFT RESET，不变 */
#define TFT_BACKLIGHT  GPIO_NUM_47  /* TFT BL/LED，由 GPIO18 改接 */

/* 颜色定义 (RGB565格式) */
#define COLOR_BLACK   0x0000
#define COLOR_WHITE   0xFFFF
#define COLOR_RED     0xF800
#define COLOR_GREEN   0x07E0
#define COLOR_BLUE    0x001F
#define COLOR_YELLOW  0xFFE0
#define COLOR_CYAN    0x07FF
#define COLOR_MAGENTA 0xF81F

/* 全局面板句柄声明，供其他文件使用 */
extern esp_lcd_panel_handle_t panel_handle;

/* 函数声明 */
esp_err_t lcd_init(void);
void lcd_fill_screen(uint16_t color);
void lcd_set_backlight(uint8_t state);

#endif // LCD_H
