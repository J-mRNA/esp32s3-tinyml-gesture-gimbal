/**
 * @file gesture_service.h
 * @brief ESP32-S3 端侧 TinyML 手势识别服务（ESP-DL 官方模型）。
 *
 * 数据流：RGB565 帧 -> HandDetect -> 最高置信度手部框 -> HandGestureRecognizer。
 * 本模块只做推理，不负责显示、UART 或云台控制。
 */
#ifndef GESTURE_SERVICE_H
#define GESTURE_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GESTURE_SERVICE_NAME_MAX 16

typedef struct {
    bool hand_found;       /**< 当前帧是否检测到手。 */
    bool classified;       /**< 本帧是否执行了手势分类（未执行时由调用方保留上次结果）。 */
    bool verifier_used;    /**< 是否由自训练的 one 校验模型兜底命中。 */
    float verifier_one_score; /**< one 校验模型概率；未运行时为 0。 */
    uint8_t detection_count; /**< 本帧手部检测框数量（最多记录 255）。 */
    float hand_score;      /**< 手部检测置信度。 */
    int gesture_id;        /**< 0..10 为官方类别顺序；-1 表示未知。 */
    char gesture_name[GESTURE_SERVICE_NAME_MAX];
    float score;           /**< 手势分类置信度。 */
    int16_t box_x;         /**< 手部框左上角 x（原图坐标）。 */
    int16_t box_y;         /**< 手部框左上角 y（原图坐标）。 */
    int16_t box_w;         /**< 手部框宽度（像素）。 */
    int16_t box_h;         /**< 手部框高度（像素）。 */
    uint32_t detect_us;    /**< 手部检测耗时（含预处理、模型、后处理）。 */
    uint32_t classify_us;  /**< 手势分类耗时（含裁剪预处理、模型、后处理）。 */
    uint32_t verifier_us;  /**< one 校验模型耗时；未运行时为 0。 */
} gesture_service_result_t;

/**
 * @brief 创建官方手部检测和手势识别对象。模型在首次推理时惰性加载。
 */
esp_err_t gesture_service_init(void);

/**
 * @brief 对一帧已转换为 RGB565 小端字节序的 QVGA 图像执行手部检测。
 *
 * @param rgb565 当前相机帧，RGB565LE，原图尺寸 320x240。
 * @param width  图像宽度，必须为 320。
 * @param height 图像高度，必须为 240。
 * @param classify true 时对最高置信度手部框执行手势分类；false 时仅检测位置。
 * @param result  输出结果；hand_found=false 时其余字段无效。
 */
esp_err_t gesture_service_process(const uint16_t *rgb565, uint16_t width, uint16_t height,
                                  bool classify, gesture_service_result_t *result);

#ifdef __cplusplus
}
#endif

#endif /* GESTURE_SERVICE_H */
