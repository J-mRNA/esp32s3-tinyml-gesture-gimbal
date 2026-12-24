/**
 * @file camera_config.h
 * @brief 摄像头可调参数纯 C 模型（ESP32 与 STM32 共用同一份源码，保持字节一致）。
 *
 * 参数范围逐一对照 esp32-camera 官方 OV3660 setter 源码：
 *   brightness  -3..3   (当前默认 +1)
 *   contrast    -3..3   (当前默认 0)
 *   saturation  -4..4   (当前默认 0)
 *   ae_level    -5..5   (当前默认 -3)
 *   aec_value   0..1200 (手动曝光值；驱动还会按 VTS 上限收敛，仅自动曝光关闭时写入)
 *   agc_gain    0..64   (驱动 set_agc_gain 允许 0..64；仅自动增益关闭时写入)
 *   wb_mode     0..4    (0=Auto, 1=Sunny[当前默认], 2=Cloudy, 3=Office, 4=Home)
 *
 * 5 个开关值均为 0/1。刻意不开放 sharpness：驱动 set_sharpness 一次改写 9 个锐化
 * 微调寄存器，无法用单一档位精确还原本板 sensor_default_regs 的锐化表。
 */
#ifndef CAMERA_CONFIG_H
#define CAMERA_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAMERA_CONFIG_PAYLOAD_LEN 16u
#define CAMERA_CONFIG_NUMERIC_COUNT 7u

/* camera_params_t 内 5 个布尔字段的线协议位掩码。 */
#define CAMERA_CFG_BOOL_EXPOSURE_CTRL (1u << 0)
#define CAMERA_CFG_BOOL_GAIN_CTRL     (1u << 1)
#define CAMERA_CFG_BOOL_WHITEBAL      (1u << 2)
#define CAMERA_CFG_BOOL_HMIRROR       (1u << 3)
#define CAMERA_CFG_BOOL_VFLIP         (1u << 4)
#define CAMERA_CFG_BOOL_VALID_MASK    0x1Fu

/* 摄像头设置命令（下行 CAM_REQ.cmd）。 */
#define CAM_CMD_GET          0x01u  /**< 仅读取当前配置并立即回 CAM_STATE。 */
#define CAM_CMD_SET          0x02u  /**< 预览应用（不持久化到 NVS）。 */
#define CAM_CMD_SAVE         0x03u  /**< 应用并写入 NVS，作为断电后保留的用户配置。 */
#define CAM_CMD_RESET_DEFAULT 0x04u /**< 恢复当前出厂基线默认配置并写入 NVS。 */

/* 命令执行结果码（CAM_STATE.result_code）。 */
#define CAM_RESULT_OK            0u
#define CAM_RESULT_INVALID_ARG   1u
#define CAM_RESULT_APPLY_FAILED  2u
#define CAM_RESULT_NVS_FAILED    3u
#define CAM_RESULT_BAD_CMD       4u
#define CAM_RESULT_NOT_READY     5u

/* CAM_STATE.state_flags。 */
#define CAM_STATE_FLAG_READY     (1u << 0) /**< 摄像头与参数服务已就绪。 */
#define CAM_STATE_FLAG_DIRTY     (1u << 1) /**< 当前运行参数与最近保存的 NVS 配置不同（预览中）。 */
#define CAM_STATE_FLAG_CUSTOM    (1u << 2) /**< 当前/默认基线配置不同。 */
#define CAM_STATE_FLAG_NVS_OK    (1u << 3) /**< ESP32 NVS 子系统初始化成功。 */
#define CAM_STATE_FLAG_ERROR     (1u << 4) /**< 最近一次命令执行失败；下次成功命令后清除。 */
#define CAM_STATE_FLAG_ACK_VALID (1u << 5) /**< ack_cmd/ack_seq 对应当前响应；周期广播帧该位为 0。 */

typedef struct {
    int16_t brightness;      /* -3..3 */
    int16_t contrast;        /* -3..3 */
    int16_t saturation;      /* -4..4 */
    int16_t ae_level;        /* -5..5 */
    int16_t aec_value;       /* 0..1200 */
    int16_t agc_gain;        /* 0..64 */
    int16_t wb_mode;         /* 0..4 */
    int16_t exposure_ctrl;   /* 自动曝光 0/1 */
    int16_t gain_ctrl;       /* 自动增益 0/1 */
    int16_t whitebal;        /* 白平衡总开关 0/1 */
    int16_t hmirror;         /* 水平镜像 0/1 */
    int16_t vflip;           /* 垂直翻转 0/1 */
} camera_params_t;

/** @brief 严格校验所有数值范围和布尔字段是否只含 0/1。 */
bool camera_config_is_valid(const camera_params_t *cfg);

/** @brief 将数值参数收敛到合法范围，布尔参数归一化为 0/1。cfg 为 NULL 时为空操作。 */
void camera_config_clamp(camera_params_t *cfg);

/** @brief 逐字段比较两份配置（忽略结构体填充字节）。 */
bool camera_config_equal(const camera_params_t *a, const camera_params_t *b);

/**
 * @brief 打包为固定 16 字节小端载荷：[0..13] 7 个 int16，[14] 5 个开关位，[15] 保留 0。
 */
void camera_config_pack(const camera_params_t *cfg,
                        uint8_t out[CAMERA_CONFIG_PAYLOAD_LEN]);

/**
 * @brief 从 16 字节载荷解包（忽略保留字节，未知高开关位忽略），填充 cfg。
 * @return 解包后的字段是否通过 camera_config_is_valid。
 */
bool camera_config_unpack(const uint8_t in[CAMERA_CONFIG_PAYLOAD_LEN],
                          camera_params_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* CAMERA_CONFIG_H */
