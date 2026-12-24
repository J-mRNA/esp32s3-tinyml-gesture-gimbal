idf_component_register(SRCS "lcd.c"
                INCLUDE_DIRS "include"
                REQUIRES esp_lcd esp_lcd_ili9488 driver spi_flash)
