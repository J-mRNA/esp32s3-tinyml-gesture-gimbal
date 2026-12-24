/**
 * @file gesture_uart.h
 * @brief ESP32-S3 -> STM32F103 手势跟踪结果 UART 链路（USART1，3.3 V TTL）。
 *
 * 上行：36 字节固定帧，包含手部框中心、框尺寸、画面尺寸、目标中心、
 *       归一化偏差、手势编号/置信度、时间戳与 CRC16。
 * 下行：12 字节固定帧，STM32 用于 ACK、心跳/状态及启停请求。
 *
 * 默认引脚：GPIO1 = ESP32 TX -> STM32 RX；GPIO2 = ESP32 RX <- STM32 TX。
 * GPIO2 同时是 Freenove 板载 LED；作为 RX 时外部 TX 空闲高电平可能点亮 LED，
 * 不影响 UART 逻辑。两板必须共地，GPIO 不得接 5 V。
 */
#ifndef GESTURE_UART_H
#define GESTURE_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "camera_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GESTURE_UART_PORT_NUM       1       /**< ESP32-S3 UART_NUM_1。 */
/** 板间链路总开关：0 = 静默待机（不发不收，init 返回 ESP_ERR_NOT_SUPPORTED）。 */
#define GESTURE_UART_ENABLE         1
#define GESTURE_UART_TX_GPIO        1       /**< ESP32 TX -> STM32 RX。 */
#define GESTURE_UART_RX_GPIO        2       /**< ESP32 RX <- STM32 TX。 */
#define GESTURE_UART_BAUD_RATE      115200
#define GESTURE_UART_TX_BUFFER      2048
#define GESTURE_UART_RX_BUFFER      1024

#define GESTURE_UART_SOF0           0xA5u
#define GESTURE_UART_SOF1           0x5Au
#define GESTURE_UART_VERSION        0x01u
#define GESTURE_UART_TYPE_TRACKING  0x01u  /**< ESP32 -> STM32 跟踪结果。 */
#define GESTURE_UART_TYPE_HEARTBEAT 0x02u  /**< ESP32 -> STM32 无图像帧时心跳。 */
#define GESTURE_UART_TYPE_CAMERA_STATE 0x03u /**< ESP32 -> STM32 摄像头参数状态（36B）。 */
#define GESTURE_UART_TYPE_LINK      0x10u  /**< STM32 -> ESP32 状态/ACK。 */
#define GESTURE_UART_TYPE_CAMERA_REQ 0x20u /**< STM32 -> ESP32 摄像头参数请求（36B）。 */

#define GESTURE_UART_TRACKING_FRAME_LEN 36u
#define GESTURE_UART_LINK_FRAME_LEN     12u
#define GESTURE_UART_CAMERA_STATE_FRAME_LEN 36u
#define GESTURE_UART_CAMERA_REQ_FRAME_LEN   36u
#define GESTURE_UART_CAM_CMD_QUEUE_LEN      4u

/** HAND_VALID=1：本帧有可用于云台的位置（实测，或 HAND_COASTING=1 的短时保持）。 */
#define GESTURE_UART_FLAG_HAND_VALID      (1u << 0)
/** GESTURE_VALID=1：仅有新的实测框分类结果，且是有效手势类、置信度 >= 50%。 */
#define GESTURE_UART_FLAG_GESTURE_VALID   (1u << 1)
#define GESTURE_UART_FLAG_VERIFIER_USED   (1u << 2)
#define GESTURE_UART_FLAG_HAND_CENTERED   (1u << 3) /**< |offset| <= 50 permille。 */
/** HAND_COASTING=1：位置是最后一次实测框的短时保持值，不是本帧新检测。 */
#define GESTURE_UART_FLAG_HAND_COASTING   (1u << 4)

#define GESTURE_UART_LINK_READY           (1u << 0)
#define GESTURE_UART_LINK_TRACKING_ENABLE (1u << 1)
#define GESTURE_UART_LINK_ESTOP           (1u << 2)

typedef struct {
    uint8_t flags;               /**< GESTURE_UART_FLAG_*。 */
    uint8_t gesture_id;          /**< 0..10 官方类别序号；无手为 0xFF。 */
    uint8_t gesture_confidence;  /**< 0..100（百分比）。 */
    uint8_t hand_score;          /**< 0..100；COASTING 时为最后匹配到的实测置信度。 */
    uint16_t seq;                /**< 上行结果序号，由 build 调用方填写。 */
    uint16_t center_x;           /**< 手部框中心 x，像素。 */
    uint16_t center_y;           /**< 手部框中心 y，像素。 */
    int16_t offset_x_permille;   /**< (center_x-target_x)/target_x*1000，右偏为正。 */
    int16_t offset_y_permille;   /**< (center_y-target_y)/target_y*1000，下偏为正。 */
    uint16_t box_w;              /**< 跟踪框宽，像素；COASTING 时为最后实测框。 */
    uint16_t box_h;              /**< 跟踪框高，像素；COASTING 时为最后实测框。 */
    uint16_t frame_w;            /**< 图像宽，通常 320。 */
    uint16_t frame_h;            /**< 图像高，通常 240。 */
    uint16_t target_x;           /**< 画面中心 x，通常 160。 */
    uint16_t target_y;           /**< 画面中心 y，通常 120。 */
    uint32_t timestamp_ms;       /**< ESP32 处理该帧时的单调毫秒时间戳。 */
} gesture_uart_tracking_t;

typedef struct {
    bool has_status;
    uint8_t link_flags;          /**< GESTURE_UART_LINK_*。 */
    uint8_t command;             /**< 0 none, 1 enable tracking, 2 stop。 */
    uint16_t ack_seq;            /**< STM32 最近正确解析的上行 seq。 */
    uint16_t stm32_uptime_ms;    /**< STM32 低 16 位运行毫秒。 */
    uint32_t rx_frames;          /**< ESP32 收到的合法下行帧计数。 */
    uint32_t crc_errors;
    uint32_t format_errors;
    uint32_t last_rx_esp_ms;     /**< 最后合法下行到达时的 ESP32 毫秒时间戳。 */
    uint32_t cam_rx_cmds;        /**< 收到的 CRC 合法摄像头请求总数。 */
    uint32_t cam_queue_drops;    /**< 请求队列满导致的丢弃数（由 STM32 重试兜底）。 */
} gesture_uart_link_status_t;

typedef struct {
    uint8_t cmd;                 /**< CAM_CMD_GET / SET / SAVE / RESET_DEFAULT。 */
    uint8_t seq;                 /**< 请求序号；重试时保持不变，ESP32 据此去重。 */
    camera_params_t config;      /**< SET/SAVE 使用；GET/RESET 忽略但始终填充完整字段。 */
} gesture_uart_camera_cmd_t;

typedef struct {
    uint8_t state_flags;         /**< CAM_STATE_FLAG_*。 */
    uint8_t result_code;         /**< CAM_RESULT_*。 */
    uint8_t ack_cmd;             /**< 被确认命令；周期广播为 0。 */
    uint8_t ack_seq;             /**< 被确认请求 seq；周期广播为 0。 */
    uint16_t revision;           /**< 摄像头实际参数版本号。 */
    camera_params_t config;      /**< 驱动回读后的当前配置。 */
} gesture_uart_camera_state_t;

/** @brief 初始化 UART1 引脚/驱动/参数。只能调用一次。 */
esp_err_t gesture_uart_init(void);

/** @brief 发送一帧跟踪结果；seq 由模块自动递增。不等待发送完成。 */
esp_err_t gesture_uart_send_tracking(const gesture_uart_tracking_t *tracking);

/** @brief 发送一帧心跳（无摄像头/推理停顿期间保持链路活性）。 */
esp_err_t gesture_uart_send_heartbeat(uint32_t timestamp_ms);

/** @brief 读取并解析 STM32 下行状态帧，返回本次是否新增合法帧。非阻塞。 */
bool gesture_uart_poll_rx(void);

/** @brief 复制当前链路状态。 */
void gesture_uart_get_link_status(gesture_uart_link_status_t *status);

/** @brief 组一帧 36 字节 tracking 帧；供发送和协议测试复用。 */
size_t gesture_uart_build_tracking_frame(const gesture_uart_tracking_t *tracking,
                                         uint8_t frame[GESTURE_UART_TRACKING_FRAME_LEN]);
/** @brief 组一帧 36 字节 heartbeat 帧。 */
size_t gesture_uart_build_heartbeat_frame(uint16_t seq, uint32_t timestamp_ms,
                                          uint8_t frame[GESTURE_UART_TRACKING_FRAME_LEN]);
/** @brief CRC-16/CCITT-FALSE：poly 0x1021，init 0xFFFF，不反转，无 xorout。 */
uint16_t gesture_uart_crc16(const uint8_t *data, size_t len);

/** @brief 非阻塞取出一帧已校验的摄像头请求（FIFO），无请求返回 false。 */
bool gesture_uart_take_camera_cmd(gesture_uart_camera_cmd_t *out);

/** @brief 发送 36 字节摄像头状态帧（立即应答或周期广播）。 */
esp_err_t gesture_uart_send_camera_state(const gesture_uart_camera_state_t *state);

/** @brief 组帧函数（纯 C 字节逻辑，供主机协议互通测试复用）。 */
size_t gesture_uart_build_camera_state_frame(
    const gesture_uart_camera_state_t *state,
    uint8_t frame[GESTURE_UART_CAMERA_STATE_FRAME_LEN]);
size_t gesture_uart_build_camera_req_frame(
    const gesture_uart_camera_cmd_t *cmd,
    uint8_t frame[GESTURE_UART_CAMERA_REQ_FRAME_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* GESTURE_UART_H */
