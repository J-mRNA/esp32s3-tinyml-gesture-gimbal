// lcd.c
#include "lcd.h"
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdlib.h>
#include "esp_lcd_ili9488.h"

static const char *TAG = "lcd_driver";

/* 全局变量定义 */
esp_lcd_panel_handle_t panel_handle = NULL;
static esp_lcd_panel_io_handle_t io_handle = NULL;

esp_err_t lcd_init(void) {
    esp_err_t ret;

    // 1. 配置并初始化SPI总线
    spi_bus_config_t buscfg = {
        .miso_io_num = -1,
        .mosi_io_num = SPI_MOSI,
        .sclk_io_num = SPI_CLOCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * 3,
        .flags = 0,
        .intr_flags = 0
    };
    
    ret = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI bus initialization failed");
        return ret;
    }

    // 2. 配置LCD IO接口
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = TFT_DC,
        .cs_gpio_num = SPI_CS,
        .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
        .on_color_trans_done = NULL,
        .user_ctx = NULL,
        .flags = {
            .dc_low_on_data = 0,
            .octal_mode = 0,
            .lsb_first = 0,
            .cs_high_active = 0
        }
    };
    
    ret = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LCD IO interface creation failed");
        return ret;
    }

    // 3. 配置LCD面板
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = TFT_RESET,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 18,
        .flags = {
            .reset_active_high = 0,
        }
    };
    
    ret = esp_lcd_new_panel_ili9488(io_handle, &panel_config, DISPLAY_WIDTH * 10 * 3, &panel_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ILI9488 panel creation failed");
        return ret;
    }

    // 4. 初始化面板
    esp_lcd_panel_reset(panel_handle);
    esp_lcd_panel_init(panel_handle);
    esp_lcd_panel_disp_on_off(panel_handle, true);

    // 5. 配置背光GPIO
    gpio_config_t bk_gpio_config = {
        .pin_bit_mask = (1ULL << TFT_BACKLIGHT),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&bk_gpio_config);
    lcd_set_backlight(1); // 默认打开背光

    ESP_LOGI(TAG, "LCD initialization complete");
    return ESP_OK;
}

void lcd_fill_screen(uint16_t color) {
    if (panel_handle == NULL) return;

    size_t buffer_size = DISPLAY_WIDTH * 10 * sizeof(uint16_t);
    uint16_t *buffer = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA);
    
    if (buffer == NULL) {
        ESP_LOGE(TAG, "Failed to allocate screen buffer");
        return;
    }
    
    for (int i = 0; i < DISPLAY_WIDTH * 10; i++) {
        buffer[i] = color;
    }
    
    for (int y = 0; y < DISPLAY_HEIGHT; y += 10) {
        int block_height = (y + 10 > DISPLAY_HEIGHT) ? (DISPLAY_HEIGHT - y) : 10;
        esp_lcd_panel_draw_bitmap(panel_handle, 0, y, DISPLAY_WIDTH, y + block_height, buffer);
    }
    
    heap_caps_free(buffer);
    vTaskDelay(pdMS_TO_TICKS(50));
}

void lcd_set_backlight(uint8_t state) {
    gpio_set_level(TFT_BACKLIGHT, state);
}