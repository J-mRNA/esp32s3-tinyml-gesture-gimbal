# ESP32-S3 → STM32F103 手势跟踪 UART 协议说明

版本：`1.0`（固件协议 `VER=0x01`；2026-12-24 兼容扩展 `FLAGS.bit4=HAND_COASTING`，帧长/版本不变）
日期：2026-12-24  
适用固件：`AI ESP32` 最终版（官方 ESP-DL 手势分类 + 自训练 one 校验 + 双阈值手部轨迹/COAST + UART 跟踪输出）

## 1. 作用与边界

ESP32-S3 负责：

- OV3660 采集 320×240 图像、ESP-DL 检测手部框与手势；
- 计算手部框中心 `(center_x, center_y)`；
- 计算手部中心相对画面中心 `(target_x, target_y)=(160,120)` 的归一化偏差；
- 通过 USART 周期发送结果；同时接收 STM32 的 ACK / 状态 / 启停请求。

STM32F103 负责：

- 解析本协议，取得手部位置误差、手势和链路状态；
- 用视觉误差做 PID/PD（或增量式 PD）控制；
- 输出两路舵机 PWM，使手部框中心尽量回到 `(160,120)`。

**ESP32 不发 PWM、不直接控制舵机；STM32 不依赖 ESP32 的 Wi-Fi/电脑。**

---

## 2. 接线与 UART 参数

| 项目 | 值 |
|---|---|
| ESP32-S3 控制器 | `UART_NUM_1`（USART1） |
| 波特率 / 格式 | `115200 8N1`，无硬件流控 |
| ESP32 TX 引脚 | **GPIO1** → STM32 RX |
| ESP32 RX 引脚 | **GPIO2** ← STM32 TX |
| 电平 | **3.3 V TTL**，不能接 RS232/5 V |
| 地线 | ESP32 GND 与 STM32 GND **必须共地** |

建议接 STM32F103RCT6 的 **USART2**（板载 CH340 用 USART1，避免占用下载/调试口）：

| ESP32-S3 | 方向 | STM32F103RCT6 USART2 |
|---|---|---|
| GPIO1（TX） | → | PA3（USART2_RX） |
| GPIO2（RX） | ← | PA2（USART2_TX） |
| GND | — | GND |

说明：

- GPIO1、GPIO2 是 Freenove ESP32-S3 WROOM 上未被摄像头/TFT 占用的引脚；GPIO2 同时是板载 LED，作为 RX 时 STM32 TX 空闲高电平可能点亮 LED，这是正常现象。
- 避开了摄像头、TFT、控制台 UART0(43/44)、Strapping(0/3/45/46)、Octa PSRAM(35~37)、SD(38~40)、USB(19/20)、WS2812(48)。
- STM32 与 ESP32 独立供电时也要共地；舵机电源另外供电，不能从 ESP32 3.3 V 取电。
- 上行 36 B/帧，以 5.3 fps 估算约 `36×10×5.3≈1.91 kbit/s`，占 115200 带宽约 17%，余量充足。
- ESP32 侧驱动采用 ESP-IDF `driver/uart.h` 官方流程：`uart_driver_install → uart_param_config → uart_set_pin`。参考 [ESP-IDF v5.5.2 UART 文档](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/peripherals/uart.html) 和 [官方 uart_echo 示例](https://github.com/espressif/esp-idf/blob/v5.5.2/examples/peripherals/uart/uart_echo/main/uart_echo_example_main.c)。

---

## 3. 上行：ESP32 → STM32 跟踪结果

### 3.1 固定帧总览（36 字节，多字节小端序）

| 偏移 | 长度 | 字段 | 类型 | 说明 |
|---:|---:|---|---|---|
| 0 | 1 | SOF0 | uint8 | `0xA5` |
| 1 | 1 | SOF1 | uint8 | `0x5A` |
| 2 | 1 | VER | uint8 | 协议版本 `0x01` |
| 3 | 1 | TYPE | uint8 | `0x01` 跟踪结果；`0x02` 心跳 |
| 4 | 1 | FLAGS | uint8 | 见 3.2 |
| 5 | 1 | GESTURE_ID | uint8 | 手势编号，无手势/无手为 `0xFF` |
| 6 | 1 | GESTURE_CONF | uint8 | 手势置信度百分比 `0~100` |
| 7 | 1 | HAND_SCORE | uint8 | 手部检测分数百分比 `0~100`；`HAND_COASTING=1` 时为最后一次匹配到的实测分数 |
| 8 | 2 | SEQ | uint16 LE | 跟踪结果序号，每发一帧加 1（回绕） |
| 10 | 2 | CENTER_X | uint16 LE | 跟踪框中心 x，像素；`HAND_COASTING=1` 时为最后实测框中心 |
| 12 | 2 | CENTER_Y | uint16 LE | 跟踪框中心 y，像素；`HAND_COASTING=1` 时为最后实测框中心 |
| 14 | 2 | OFFSET_X | int16 LE | 归一化水平偏差（‰），右偏为正 |
| 16 | 2 | OFFSET_Y | int16 LE | 归一化垂直偏差（‰），下偏为正 |
| 18 | 2 | BOX_W | uint16 LE | 跟踪框宽，像素；`HAND_COASTING=1` 时为最后实测框宽 |
| 20 | 2 | BOX_H | uint16 LE | 跟踪框高，像素；`HAND_COASTING=1` 时为最后实测框高 |
| 22 | 2 | FRAME_W | uint16 LE | 图像宽，当前 320 |
| 24 | 2 | FRAME_H | uint16 LE | 图像高，当前 240 |
| 26 | 2 | TARGET_X | uint16 LE | 目标中心 x，当前 160 |
| 28 | 2 | TARGET_Y | uint16 LE | 目标中心 y，当前 120 |
| 30 | 4 | TIMESTAMP_MS | uint32 LE | ESP32 处理时刻，`esp_timer` 单调毫秒低 32 位 |
| 34 | 2 | CRC16 | uint16 LE | CRC-16/CCITT-FALSE，覆盖偏移 **2~33 共 32 字节** |

心跳 `TYPE=0x02` 使用同样的 36 字节布局：`FLAGS=0`、`GESTURE_ID=0xFF`，仅 `SEQ` 与 `TIMESTAMP_MS` 有效；其余字段为 0。ESP32 在摄像头/推理暂无新帧时约每 500 ms 发送心跳。

### 3.2 FLAGS 位定义

| 位 | 名称 | 含义 |
|---:|---|---|
| bit0 | `HAND_VALID` | 本帧有可用于云台的跟踪位置（实测，或 `HAND_COASTING=1` 的短时保持）；为 0 时中心/框/偏差无效，应视为未检测到手 |
| bit1 | `GESTURE_VALID` | **本帧有新的实测框**、分类为有效命令类（非 `no_gesture/no_hand/unknown`），且分类置信度 ≥ 50%；COAST 帧恒为 0 |
| bit2 | `VERIFIER_USED` | 当前实测 `one` 结果由自训练 INT8 校验模型兜底命中；COAST 帧为 0 |
| bit3 | `HAND_CENTERED` | `|OFFSET_X| ≤ 50‰` 且 `|OFFSET_Y| ≤ 50‰`（约画面宽高各 ±5% 死区） |
| bit4 | `HAND_COASTING` | 本帧没有匹配到新的手部检测，位置框/偏差/`HAND_SCORE` 是最后一次实测值的短时保持（COAST）；`HAND_VALID=1` |
| bit5~7 | 保留 | 发送为 0，接收方忽略 |

**跟踪连续性扩展（2026-12-24）**：ESP32 手部检测器原始阈值降到 `0.15`，本地轨迹状态机做双门限：

- 实测持续命中：`HAND_VALID=1, HAND_COASTING=0`，位置/手势正常更新；
- 锁定后连续最多 2 帧无匹配：`HAND_VALID=1, HAND_COASTING=1, GESTURE_VALID=0`，保持最后一次实测框，供云台继续平滑跟踪；
- 连续漏检超过 2 帧（5.4 fps 下约 0.55 s 后）：`HAND_VALID=0`，STM32 冻结按现有无手策略处理；
- 因此 `HAND_VALID=1` 表示“位置可用于控制”，不再等价于“本帧刚检到原始框”；需要区分实测/保持时看 bit4。只做云台位置环的接收方仍可只用 `HAND_VALID`，旧接收方忽略 bit4 也向后兼容；手势命令触发必须用 `GESTURE_VALID=1`，COAST 帧不会重复触发命令。

### 3.3 手势编号 `GESTURE_ID`

| ID | 名称 | 类别 |
|---:|---|---|
| 0 | `one` | 有效 |
| 1 | `two` | 有效 |
| 2 | `three` | 有效 |
| 3 | `four` | 有效 |
| 4 | `five` | 有效 |
| 5 | `like` | 有效 |
| 6 | `ok` | 有效 |
| 7 | `no_gesture` | 无效手势 |
| 8 | `call` | 有效 |
| 9 | `dislike` | 有效 |
| 10 | `no_hand` | 无效 |
| 255 (`0xFF`) | 无 | 无手/未知/无效；以 `FLAGS.GESTURE_VALID` 为准 |

STM32 只应以 `GESTURE_VALID=1` 的 `GESTURE_ID` 触发离散模式；跟踪位置只看 `HAND_VALID`，不要求当前手势是某个数字。COAST 帧的 `GESTURE_ID/GESTURE_CONF` 保留最后一次分类信息，但 `GESTURE_VALID=0, VERIFIER_USED=0`，不能作为新的手势命令。

### 3.4 坐标与误差定义

图像原点在左上角，x 向右、y 向下，当前 `FRAME_W=320, FRAME_H=240`：

```text
TARGET_X = FRAME_W / 2 = 160
TARGET_Y = FRAME_H / 2 = 120
CENTER_X = BOX_X + BOX_W / 2     // 整数除
CENTER_Y = BOX_Y + BOX_H / 2

OFFSET_X = clamp((CENTER_X - TARGET_X) * 1000 / TARGET_X, -1000, +1000)
OFFSET_Y = clamp((CENTER_Y - TARGET_Y) * 1000 / TARGET_Y, -1000, +1000)
```

- `OFFSET_X > 0`：手在目标中心**右侧**；`OFFSET_X < 0` 在左侧；
- `OFFSET_Y > 0`：手在目标中心**下方**；`OFFSET_Y < 0` 在上方；
- `±1000‰` 对应画面边缘；`0` 表示居中；
- 整数除法向零截断。`target_x/y` 固定为画面中心，当前高 320×240。
- 无手帧（COAST 保持期满后）：`FLAGS=0`、`GESTURE_ID=0xFF`、`CENTER_X/Y=0`、`OFFSET_X/Y=0`、`BOX_W/H=0`。STM32 必须按 `HAND_VALID=0` 处理，不能把 `OFFSET=0` 当成已居中。
- COAST 保持帧的 `CENTER/OFFSET/BOX` 仍为最后实测框的非零值，`HAND_SCORE` 为最后实测分数；不代表新检测或新分类。

STM32 可将误差转为浮点：

```c
float ex = (float)frame.offset_x_permille / 1000.0f;
float ey = (float)frame.offset_y_permille / 1000.0f;
```

PD/PID 输出用于减小 `ex/ey`。机械安装方向决定舵机正方向：先离线标定“输出正 → 画面中手向左还是向右移动”，再选择符号；`ex` 对应水平 pan 轴，`ey` 对应俯仰 tilt 轴。控制周期约 5 Hz，建议 PD/增量式 PID、死区、输出限幅与掉线保护，详见原调研报告。

### 3.5 CRC-16/CCITT-FALSE

- 多项式 `0x1021`，初值 `0xFFFF`，不反转输入/输出，异或输出 `0x0000`；
- 覆盖偏移 2~33，共 32 字节；结果以小端写入偏移 34、35；
- 标准校验：对 ASCII `"123456789"`（9 字节）结果应为 `0x29B1`。

C 参考：

```c
uint16_t crc16_ccitt_false(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0xFFFF;
    for (uint32_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; ++b)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}
```

### 3.6 实例帧（均为实际 36 字节，空格分隔）

**A. 居中有效 `one`，校验模型兜底：** `FLAGS=0x0B`(HAND+GESTURE+VERIFIER+CENTERED)，`id=0`，`conf=92%`，`hand=88%`，`seq=1`，中心 `(160,120)`，偏差 `(0,0)`，框 `120×80`，`timestamp=123456`：

```text
A5 5A 01 01 0B 00 5C 58 01 00 A0 00 78 00 00 00 00 00 78 00 50 00 40 01 F0 00 A0 00 78 00 40 E2 01 00 D7 CE
```

**B. 手偏右/偏上，无有效手势：** `FLAGS=0x01`，`id=0xFF`，中心 `(220,60)`，偏差 `(+375,-500)`，框 `80×70`，`seq=42`，`timestamp=123456`：

```text
A5 5A 01 01 01 FF 00 48 2A 00 DC 00 3C 00 77 01 0C FE 50 00 46 00 40 01 F0 00 A0 00 78 00 40 E2 01 00 D4 B2
```

**C. 居中有效 `five`：** `FLAGS=0x0B`，`id=4`，`conf=99%`，`hand=85%`，`seq=7`，中心 `(160,120)`，偏差0，框 `130×150`，`timestamp=234567`：

```text
A5 5A 01 01 0B 04 63 55 07 00 A0 00 78 00 00 00 00 00 82 00 96 00 40 01 F0 00 A0 00 78 00 47 94 03 00 46 E5
```

**D. 无手帧：** `FLAGS=0`，`id=0xFF`，`seq=43`，各位置字段0，`timestamp=123500`：

```text
A5 5A 01 01 00 FF 00 00 2B 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 6C E2 01 00 E4 73
```

**E. 心跳：** `TYPE=0x02`，`seq=0`，`timestamp=123456`：

```text
A5 5A 01 02 00 FF 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 E2 01 00 D2 60
```

---

## 4. 下行：STM32 → ESP32 ACK / 状态 / 控制

STM32 每收到一帧上行并成功解析后，建议回一帧 12 字节 LINK 状态；即使没有新命令也可回 ACK。若下行完全缺失，ESP32 上行仍持续工作，只是收不到 ACK/控制状态。

| 偏移 | 长度 | 字段 | 类型 | 说明 |
|---:|---:|---|---|---|
| 0 | 1 | SOF0 | uint8 | `0xA5` |
| 1 | 1 | SOF1 | uint8 | `0x5A` |
| 2 | 1 | VER | uint8 | `0x01` |
| 3 | 1 | TYPE | uint8 | `0x10` LINK 状态/ACK |
| 4 | 1 | LINK_FLAGS | uint8 | bit0 STM32_READY；bit1 TRACKING_ENABLE；bit2 ESTOP/FAULT；其余保留 |
| 5 | 1 | COMMAND | uint8 | `0` 无命令；`1` 允许/开始跟踪；`2` 停止；其余保留 |
| 6 | 2 | ACK_SEQ | uint16 LE | STM32 最近成功校验的上行 `SEQ` |
| 8 | 2 | STM32_UPTIME_MS | uint16 LE | STM32 运行毫秒低 16 位（自由计数） |
| 10 | 2 | CRC16 | uint16 LE | CRC-16/CCITT-FALSE 覆盖偏移 2~9 共 8 字节 |

ESP32 的 `gesture_uart_poll_rx()` 在每个主循环非阻塞解析，收到合法帧更新链路状态并打印 `UART RX: ack_seq=... flags=... cmd=...`。`COMMAND` 当前由 ESP32 记录供后续状态机扩展；不会直接改变识别算法。

示例：

**F. ACK_SEQ=42，READY+TRACKING_ENABLE，CMD=1，stm32_ms=1000：**

```text
A5 5A 01 10 03 01 2A 00 E8 03 BA D3
```

**G. ACK_SEQ=42，ESTOP/FAULT，CMD=2，stm32_ms=1500：**

```text
A5 5A 01 10 04 02 2A 00 DC 05 BE 5C
```

---

## 5. STM32 接收实现建议

### 5.1 中断/DMA 接收与状态机

- USART2 115200 8N1；推荐 RXNE 中断写入 ring buffer，或 DMA Circular + IDLE；不要在 ISR 内做浮点 PID。
- 主循环从 ring buffer 解析固定长度 36 字节：
  1. 找连续 `A5 5A`；`VER` 应为 `0x01`，`TYPE` 应为 `0x01/0x02`；
  2. 凑齐 36 字节后，用小端读取偏移 34~35 的 CRC，对偏移 2~33 计算 CRC，必须等于 `0x29B1` 校验算法；
  3. CRC 错/版本错时丢弃当前首字节并重新找 `A5 5A`，不要整段清空；
  4. 校验成功后读 `FLAGS`、`SEQ`、`CENTER_X/Y`、`OFFSET_X/Y` 等，写入“最新结果”邮箱；主控制任务只读邮箱，避免解析与 PID 争用数据；
  5. **短时漏检由 ESP32 的 COAST 承接**：`HAND_VALID=1, HAND_COASTING=1` 是最后实测框的短时保持值，控制环可继续按 HAND_VALID 走正常 PD，不要当成无手冻结；`HAND_COASTING` 的框是保持值，不用于触发新的手势命令。
  6. 仅当 `HAND_VALID=0` 或整帧年龄超过约 800 ms 时冻结输出；恢复后的首帧应将微分历史对齐到当前误差（令 dex=dey=0），只输出比例项，下一拍再恢复 D，避免重获/启动时 D 项突跳。
- `SEQ` 用于丢帧/乱序监测：允许周期性丢帧，不要因单次丢帧停机；若整帧流停止，应用自己的 watchdog。
- 手势命令只在 `HAND_VALID && GESTURE_VALID` 时执行；`no_gesture/no_hand` 和低置信度不动作。位置跟踪使用 `HAND_VALID`（含 COAST），与手势类别解耦：握拳可能被分类为 `no_gesture`，只要 `HAND_VALID=1` 云台仍应跟踪其位置。
- STM32 参考实现 `AI STM32/test/Core/Src/Track.c` 已同步：COAST 不冻结、短时/断链后重新捕获的首帧 `_rearm_derivative` 仅走 P；`Track.c` 的 800 ms 链接超时仍保留作最后安全兜底。

### 5.2 HAL 串口初始化要点

```c
huart2.Instance = USART2;
huart2.Init.BaudRate = 115200;
huart2.Init.WordLength = UART_WORDLENGTH_8B;
huart2.Init.StopBits = UART_STOPBITS_1;
huart2.Init.Parity = UART_PARITY_NONE;
huart2.Init.Mode = UART_MODE_TX_RX;
huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
huart2.Init.OverSampling = UART_OVERSAMPLING_16;
HAL_UART_Init(&huart2);

uint8_t byte;
HAL_UART_Receive_IT(&huart2, &byte, 1); /* 或 DMA Circular */
```

在 `HAL_UART_RxCpltCallback` 只把字节压入 ring buffer 并重新挂接收，不直接做 PID 或 `printf`。

### 5.3 ACK 应答

解析成功后可组 12 字节 LINK 帧回发：

```c
uint8_t tx[12] = {0xA5,0x5A,0x01,0x10, link_flags, command, 0,0, 0,0, 0,0};
tx[6] = seq & 0xFF; tx[7] = seq >> 8;
uint16_t ms = (uint16_t)(HAL_GetTick() & 0xFFFF);
tx[8] = ms & 0xFF; tx[9] = ms >> 8;
uint16_t crc = crc16_ccitt_false(&tx[2], 8);
tx[10] = crc & 0xFF; tx[11] = crc >> 8;
HAL_UART_Transmit_DMA(&huart2, tx, sizeof(tx));
```

（DMA 发送期间 `tx` 缓冲必须保持有效直到传输完成；简单的单帧可先用阻塞发送。）

### 5.4 控制方向标定

1. ESP32 发送 `OFFSET_X` 正值表示手在画面右侧；若要让手回到中心，摄像头必须向右转。若实际安装下舵机增大角使镜头向左，则输出符号取反。
2. `OFFSET_Y` 正值表示手在画面下方，镜头需向下俯；俯仰舵机方向同样单独标定。
3. 先上电固定舵机到中位，确认两轴方向和机械限位，再调 PD/PID。ESP32 只给视觉误差，具体控制参数、死区/限幅、舵机 PWM 由 STM32 实现。

---

## 6. 本轮 ESP32 侧验证点

- **当前状态**：2026-12-24 UART + 界面 + 手部轨迹增强固件均已编译并实机烧录，esptool 回读校验通过；ESP32 端跟踪行为、STM32 端 `Track.c` 逻辑和两端编译均验证。ESP32/STM32 双向链路、`UART TX tracking` 与 STM32 ACK 已实测；表头 `HAND_COASTING` 帧的实际无线/波形抓包、以及打开菜单 Track 后舵机的机械跟随体感仍应由真机实测确认。
- 固件编译通过；UART 初始化日志应出现 `UART1 115200 8N1 TX=GPIO1 RX=GPIO2`。
- 第一帧跟踪发送日志应出现 `UART TX tracking: flags=... center=(...) offset=(...)permille target=(160,120)`。
- 每 5 秒统计应出现 `UART link: tx=... tx_err=... rx=... crc_err=... format_err=... last_ack=...`。
- 无外接 STM32 时上行照常发送；GPIO1 可用示波器/逻辑分析仪或另一个 USB-UART 在 115200 8N1 捕获上述 36 字节帧。
- 与 STM32 连接后：TX/RX 交叉、共地，先确认 STM32 能收到 `A5 5A 01 01` 帧头并校验 CRC，再接入 PID/舵机。
