/**
 * @file gesture_uart.c
 * @brief ESP32-S3 手势跟踪 UART 链路实现（UART1，115200 8N1，3.3 V TTL）。
 */

#include "gesture_uart.h"

#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"

#define GESTURE_UART_RX_ACCUM_SIZE 48u

static const char *TAG = "gesture_uart";
static bool s_initialized = false;
static uint16_t s_tracking_seq = 0;
static uint16_t s_heartbeat_seq = 0;
static gesture_uart_link_status_t s_link_status;
static uint8_t s_rx_accum[GESTURE_UART_RX_ACCUM_SIZE];
static size_t s_rx_accum_len = 0;

static void put_u16_le(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)(value & 0xFFu);
    dst[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void put_u32_le(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)(value & 0xFFu);
    dst[1] = (uint8_t)((value >> 8) & 0xFFu);
    dst[2] = (uint8_t)((value >> 16) & 0xFFu);
    dst[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static uint16_t get_u16_le(const uint8_t *src)
{
    return (uint16_t)src[0] | ((uint16_t)src[1] << 8);
}

uint16_t gesture_uart_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static void put_crc(uint8_t *frame, size_t crc_offset, size_t covered_len)
{
    const uint16_t crc = gesture_uart_crc16(frame + 2, covered_len);
    put_u16_le(frame + crc_offset, crc);
}

size_t gesture_uart_build_tracking_frame(const gesture_uart_tracking_t *tracking,
                                         uint8_t frame[GESTURE_UART_TRACKING_FRAME_LEN])
{
    if ((tracking == NULL) || (frame == NULL)) {
        return 0;
    }
    memset(frame, 0, GESTURE_UART_TRACKING_FRAME_LEN);
    frame[0] = GESTURE_UART_SOF0;
    frame[1] = GESTURE_UART_SOF1;
    frame[2] = GESTURE_UART_VERSION;
    frame[3] = GESTURE_UART_TYPE_TRACKING;
    frame[4] = tracking->flags;
    frame[5] = tracking->gesture_id;
    frame[6] = tracking->gesture_confidence;
    frame[7] = tracking->hand_score;
    put_u16_le(frame + 8, tracking->seq);
    put_u16_le(frame + 10, tracking->center_x);
    put_u16_le(frame + 12, tracking->center_y);
    put_u16_le(frame + 14, (uint16_t)tracking->offset_x_permille);
    put_u16_le(frame + 16, (uint16_t)tracking->offset_y_permille);
    put_u16_le(frame + 18, tracking->box_w);
    put_u16_le(frame + 20, tracking->box_h);
    put_u16_le(frame + 22, tracking->frame_w);
    put_u16_le(frame + 24, tracking->frame_h);
    put_u16_le(frame + 26, tracking->target_x);
    put_u16_le(frame + 28, tracking->target_y);
    put_u32_le(frame + 30, tracking->timestamp_ms);
    put_crc(frame, 34, 32);
    return GESTURE_UART_TRACKING_FRAME_LEN;
}

size_t gesture_uart_build_heartbeat_frame(uint16_t seq, uint32_t timestamp_ms,
                                          uint8_t frame[GESTURE_UART_TRACKING_FRAME_LEN])
{
    if (frame == NULL) {
        return 0;
    }
    memset(frame, 0, GESTURE_UART_TRACKING_FRAME_LEN);
    frame[0] = GESTURE_UART_SOF0;
    frame[1] = GESTURE_UART_SOF1;
    frame[2] = GESTURE_UART_VERSION;
    frame[3] = GESTURE_UART_TYPE_HEARTBEAT;
    frame[5] = 0xFFu; /* no gesture */
    put_u16_le(frame + 8, seq);
    put_u32_le(frame + 30, timestamp_ms);
    put_crc(frame, 34, 32);
    return GESTURE_UART_TRACKING_FRAME_LEN;
}

esp_err_t gesture_uart_init(void)
{
    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

#if !GESTURE_UART_ENABLE
    ESP_LOGW(TAG, "UART link disabled by GESTURE_UART_ENABLE=0");
    return ESP_ERR_NOT_SUPPORTED;
#endif

    const uart_config_t config = {
        .baud_rate = GESTURE_UART_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_driver_install(GESTURE_UART_PORT_NUM, GESTURE_UART_RX_BUFFER,
                                        GESTURE_UART_TX_BUFFER, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install failed: %s", esp_err_to_name(err));
        return err;
    }
    err = uart_param_config(GESTURE_UART_PORT_NUM, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_param_config failed: %s", esp_err_to_name(err));
        uart_driver_delete(GESTURE_UART_PORT_NUM);
        return err;
    }
    err = uart_set_pin(GESTURE_UART_PORT_NUM, GESTURE_UART_TX_GPIO, GESTURE_UART_RX_GPIO,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin failed: %s", esp_err_to_name(err));
        uart_driver_delete(GESTURE_UART_PORT_NUM);
        return err;
    }
    uart_flush_input(GESTURE_UART_PORT_NUM);

    memset(&s_link_status, 0, sizeof(s_link_status));
    s_rx_accum_len = 0;
    s_tracking_seq = 0;
    s_heartbeat_seq = 0;
    s_initialized = true;
    ESP_LOGI(TAG, "UART%d 115200 8N1 TX=GPIO%d RX=GPIO%d", GESTURE_UART_PORT_NUM,
             GESTURE_UART_TX_GPIO, GESTURE_UART_RX_GPIO);
    return ESP_OK;
}

static esp_err_t send_frame(const uint8_t frame[GESTURE_UART_TRACKING_FRAME_LEN])
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    const int written = uart_write_bytes(GESTURE_UART_PORT_NUM, (const char *)frame,
                                         GESTURE_UART_TRACKING_FRAME_LEN);
    if (written != (int)GESTURE_UART_TRACKING_FRAME_LEN) {
        ESP_LOGW(TAG, "uart_write_bytes failed: %d/%u", written, GESTURE_UART_TRACKING_FRAME_LEN);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t gesture_uart_send_tracking(const gesture_uart_tracking_t *tracking)
{
    if ((tracking == NULL) || !s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    gesture_uart_tracking_t frame_data = *tracking;
    frame_data.seq = s_tracking_seq++;
    uint8_t frame[GESTURE_UART_TRACKING_FRAME_LEN];
    if (gesture_uart_build_tracking_frame(&frame_data, frame) != GESTURE_UART_TRACKING_FRAME_LEN) {
        return ESP_FAIL;
    }
    return send_frame(frame);
}

esp_err_t gesture_uart_send_heartbeat(uint32_t timestamp_ms)
{
    uint8_t frame[GESTURE_UART_TRACKING_FRAME_LEN];
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (gesture_uart_build_heartbeat_frame(s_heartbeat_seq++, timestamp_ms, frame) !=
        GESTURE_UART_TRACKING_FRAME_LEN) {
        return ESP_FAIL;
    }
    return send_frame(frame);
}

static void consume_rx(size_t count)
{
    if (count >= s_rx_accum_len) {
        s_rx_accum_len = 0;
        return;
    }
    memmove(s_rx_accum, s_rx_accum + count, s_rx_accum_len - count);
    s_rx_accum_len -= count;
}

static void parse_rx_accum(void)
{
    while (s_rx_accum_len > 0) {
        size_t start = 0;
        while (((start + 1u) < s_rx_accum_len) &&
               !((s_rx_accum[start] == GESTURE_UART_SOF0) &&
                 (s_rx_accum[start + 1u] == GESTURE_UART_SOF1))) {
            ++start;
        }
        if (start > 0) {
            consume_rx(start);
        }
        if (s_rx_accum_len < 2u) {
            return;
        }
        if (s_rx_accum_len < GESTURE_UART_LINK_FRAME_LEN) {
            return;
        }
        if ((s_rx_accum[2] != GESTURE_UART_VERSION) ||
            (s_rx_accum[3] != GESTURE_UART_TYPE_LINK)) {
            s_link_status.format_errors++;
            consume_rx(1);
            continue;
        }
        const uint16_t received_crc = get_u16_le(s_rx_accum + 10);
        const uint16_t expected_crc = gesture_uart_crc16(s_rx_accum + 2, 8);
        if (received_crc != expected_crc) {
            s_link_status.crc_errors++;
            consume_rx(1);
            continue;
        }
        s_link_status.has_status = true;
        s_link_status.link_flags = s_rx_accum[4];
        s_link_status.command = s_rx_accum[5];
        s_link_status.ack_seq = get_u16_le(s_rx_accum + 6);
        s_link_status.stm32_uptime_ms = get_u16_le(s_rx_accum + 8);
        s_link_status.rx_frames++;
        s_link_status.last_rx_esp_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
        consume_rx(GESTURE_UART_LINK_FRAME_LEN);
    }
}

bool gesture_uart_poll_rx(void)
{
    if (!s_initialized) {
        return false;
    }
    uint8_t incoming[32];
    int count = uart_read_bytes(GESTURE_UART_PORT_NUM, incoming, sizeof(incoming), 0);
    if (count <= 0) {
        return false;
    }
    const uint32_t before = s_link_status.rx_frames;
    size_t offset = 0;
    while (offset < (size_t)count) {
        if (s_rx_accum_len >= sizeof(s_rx_accum)) {
            consume_rx(1);
        }
        const size_t space = sizeof(s_rx_accum) - s_rx_accum_len;
        if (space == 0) {
            consume_rx(1);
        }
        size_t copy = (size_t)count - offset;
        if (copy > space) {
            copy = space;
        }
        memcpy(s_rx_accum + s_rx_accum_len, incoming + offset, copy);
        s_rx_accum_len += copy;
        offset += copy;
        parse_rx_accum();
    }
    return s_link_status.rx_frames != before;
}

void gesture_uart_get_link_status(gesture_uart_link_status_t *status)
{
    if (status == NULL) {
        return;
    }
    *status = s_link_status;
}
