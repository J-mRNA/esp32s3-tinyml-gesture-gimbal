# ESP32-S3 + OV3660 → ILI9488 实时预览与端侧手势识别

ESP-IDF 5.5.2 + ESP32-S3（Freenove ESP32-S3 WROOM，8 MB PSRAM）+ OV3660 + ILI9488 SPI LCD（320 × 480，竖屏）+ LVGL 8.4。

> 编译、烧录、引脚和摄像头调试的经验与排障步骤见 [ESP32 踩坑指南](../文档资料/01_开发指南/ESP32踩坑指南.md)。

## 端侧手势识别（TinyML / ESP-DL，2026-12-23）

- 复用乐鑫官方组件：`espressif/esp-dl` 3.3.17、`espressif/hand_detect` 0.2.2、`espressif/hand_gesture_recognition` 0.2.2；官方手部检测和官方 MobileNetV2-0.5 手势分类是主链路。
- `main/gesture/gesture_service.cpp` 把相机 RGB565LE 帧直接送入官方 `HandDetect`，对按检测分数排序的前 3 个手部框分别用官方 `MobileNetV2` 输出 11 类概率，优先选择置信度 ≥ 0.50 的有效手势；手部检测逐帧执行，手势分类默认每 2 帧执行一次（首次检测到手时立即分类）。
- **自训练 `one` 校验兜底**：官方分类器把用户 `one` 误判成 `no_hand/no_gesture` 时，对同一裁剪框运行自训练的轻量 CNN（79,586 参数，PyTorch 训练，ESP-PPQ `w8a8` 量化为 139,024 B `.espdl`）。验证集正样本召回 100%、合成负样本特异度 82.2%，阈值 0.50；命中时覆盖为 `one`，置信度为校验模型概率。模型文件为 `main/gesture/one_verifier_cnn.espdl`，训练/量化脚本和数据在 `手势数据集/training`。
- TFT 预览上叠加绿色手部框，底部 `AI GESTURE` 状态栏显示类别和置信度；类别为官方 11 类：`one/two/three/four/five/like/ok/no_gesture/call/dislike/no_hand`。
- 官方 `gesture.jpg` 本板自测通过：`one`，置信度 1.0000；最终固件稳态手部检测约 125 ms、官方分类约 71 ms、校验模型约 63 ms、无手预览循环约 5.3 fps，内部 RAM 空闲 107,183 B、最大连续块 31,744 B，PSRAM 空闲 3,466,240 B。
- **实测结果**：用户确认 2/3/4/5 识别较好、`five` 连续 87%～100%，并确认 104 张板载 `one` 帧中 `#001–#096` 可用。对其中 6 张代表性帧在 ESP32 上跑完整官方检测+分类+校验链路，6/6 均由校验模型覆盖为 `one`（概率 0.547～0.928）。尚未由用户再次实时复测 `one`；STM32 侧 UART 接收、PID 和舵机 PWM 尚未修改。

## UART 跟踪输出（ESP32 → STM32，2026-12-24）

- ESP32-S3 使用 **UART1 / 115200 8N1 / 3.3 V TTL**：`GPIO1=TX→STM32 RX`，`GPIO2=RX←STM32 TX`，两板共地；建议 STM32F103RCT6 用 USART2（PA3 RX / PA2 TX），避开板载 CH340 的 USART1。
- 每帧发送 36 字节固定二进制帧：帧头 `A5 5A`、版本/类型、标志、手势 ID/置信度、手部检测分数、序号、**手部框中心 `center_x/center_y`**、**相对画面中心的归一化偏差 `offset_x/offset_y`（‰，右/下为正）**、框宽高、图像 320×240、目标中心 160/120、毫秒时间戳、CRC16-CCITT-FALSE。
- 有手即使没有有效手势也发位置；无手发 `HAND_VALID=0`；摄像头/推理无帧时约每 500 ms 发心跳。STM32 用偏差做 PD/PID，驱动云台让手部框中心回到 `(160,120)`。
- 同时实现 STM32→ESP32 的 12 字节 LINK 下行解析（ACK_SEQ、READY/TRACKING_ENABLE/ESTOP、COMMAND、STM32 毫秒计数）。
- 完整字段、FLAGS、坐标公式、CRC、接线、STM32 接收建议和实例帧见 [docs/gesture_uart_protocol.md](docs/gesture_uart_protocol.md)。本轮只实现 ESP32 侧，STM32 的 UART 接收、PID 和舵机 PWM 尚未修改。

## 当前功能

- 上电后自动初始化 OV3660，输出 **QVGA（320 × 240）BGR565** 帧到 PSRAM，转换为 RGB565 后实时显示在界面中部 4:3 取景窗口内（居中裁切，九宫格和四角取景标记保持在上层）。
- 初始化成功且收到第一帧后，状态胶囊显示 `LIVE`，底部状态行显示 `Camera ready`；摄像头初始化失败或取帧失败时切换到 `ERROR` 并显示提示。
- 实测连续预览约 **5.5 fps**（20 MHz XCLK，采集等待约 126 ms，LVGL 刷新与 SPI 输出约 53 ms）；25 秒连续运行日志无错误或复位，见 [docs/boot_log.txt](docs/boot_log.txt)。
- 底部图库、快门、设置控件仍是视觉占位，尚未绑定点击事件；没有实现拍照、录像、相册或参数菜单。
- 离线/错误占位布局预览（由 `camera_ui.c` 在 PC 上离屏渲染，不是实拍）：[docs/camera_ui_preview.png](docs/camera_ui_preview.png)。
- `LIVE` 状态离屏渲染（注入 320×240 合成测试帧，仅验证画面层与叠加层，不是实拍）：[docs/camera_ui_live_hostrender.png](docs/camera_ui_live_hostrender.png)。

## 引脚

摄像头接口固定，按下表连接（与 Freenove FNK0085 官方文档的 Cam Pin 表一致）：

| 信号 | GPIO | 信号 | GPIO |
|---|---:|---|---:|
| CAM_SIOD / SCCB SDA | 4 | CAM_SIOC / SCCB SCL | 5 |
| CAM_VSYNC | 6 | CAM_HREF | 7 |
| CAM_PCLK | 13 | CAM_XCLK | 15 |
| CAM_Y2 / D0 | 11 | CAM_Y3 / D1 | 9 |
| CAM_Y4 / D2 | 8 | CAM_Y5 / D3 | 10 |
| CAM_Y6 / D4 | 12 | CAM_Y7 / D5 | 18 |
| CAM_Y8 / D6 | 17 | CAM_Y9 / D7 | 16 |

TFT 为避开摄像头引脚已改成：

| TFT 信号 | GPIO | 说明 |
|---|---:|---|
| SCK | 14 | 不变 |
| SDI/MOSI | 41 | 改接（避开 CAM_Y2=GPIO11） |
| CS | 42 | 改接（避开 CAM_Y6=GPIO12） |
| DC/RS | 21 | 由 GPIO17 改接 |
| RESET | 19 | 不变 |
| BL/LED | 47 | 由 GPIO18 改接 |

## 代码结构

| 文件 | 职责 |
| --- | --- |
| `main/main.c` | 启动编排、LVGL 任务调度、取帧→AI 推理→叠加显示→归还帧的主循环；打印帧率、分段耗时和内部 RAM/PSRAM 水位 |
| `main/camera/camera_service.h` / `.c` | OV3660 采集服务：固定引脚、QVGA/RGB565、PSRAM 帧缓冲、RGB565 字节序转换 |
| `main/ui/camera_ui.h` / `.c` | 纯视图层：布局、状态、取景图层；不访问摄像头或 GPIO |
| `main/gesture/gesture_service.h` / `.cpp` | ESP-DL 官方手部检测与手势分类的 C++ 封装；输出框、类别、分数和分段耗时 |
| `main/uart/gesture_uart.h` / `.c` | UART1 上行 36 B 跟踪帧、下行 12 B ACK/状态解析、CRC16 和心跳 |
| `components/LCD/` | ILI9488 / SPI LCD 驱动（TFT 引脚表） |
| `components/LVGL/lv_port/` | LVGL 显示适配层 |

依赖（ESP-IDF Component Manager 自动下载，锁在 `dependencies.lock`）：

- `espressif/esp32-camera` 2.2.0（Apache-2.0，含 `ov3660.c` 和 OV3660 寄存器配置）
- `espressif/esp_jpeg` 1.3.2（由 esp32-camera 传递引入）
- `espressif/hand_gesture_recognition` 0.2.2（MIT，TinyML 手势分类）
- `espressif/hand_detect` 0.2.2（MIT，手部检测，被手势组件依赖）
- `espressif/esp-dl` 3.3.17（MIT，官方端侧推理框架及依赖）

`main/ui` 与 `main/camera` 互不包含对方头文件，`main.c` 把 `camera_service_acquire()` 得到的帧依次交给 `gesture_service_process()` 和 `camera_ui_set_preview_frame()`；摄像头帧缓冲只由 `camera_service` 取得和归还。

## 构建与烧录（Windows）

串口为 `COM3`。工程路径含中文时，ccache 会让编译器报文件名编码错误，因此命令行构建需要禁用 ccache；接入 ESP-DL 后，链接器还会读不到中文路径下的预编译静态库 `managed_components/espressif__esp_new_jpeg/lib/esp32s3/libesp_new_jpeg.a`。**不要修改官方库**，改用纯 ASCII 工作副本构建，再把结果烧回原板：

```powershell
robocopy 'C:\Users\28468\Desktop\测试\AI ESP32' 'D:\esp_src\AI_ESP32_build' /MIR /XD .git .vscode
$env:IDF_PATH = 'D:\esp\v5.5.2\esp-idf'
$env:IDF_TOOLS_PATH = 'D:\Espressif'
$env:IDF_PYTHON_ENV_PATH = 'D:\Espressif\python_env\idf5.5_py3.11_env'
$env:Path = "$env:IDF_PYTHON_ENV_PATH\Scripts;$env:Path"
. "$env:IDF_PATH\export.ps1"
$env:IDF_CCACHE_ENABLE = '0'
Set-Location D:\esp_src\AI_ESP32_build
idf.py -B D:\esp_build\AI_ESP32_gesture_ascii2 --no-ccache build
idf.py -B D:\esp_build\AI_ESP32_gesture_ascii2 -p COM3 --no-ccache flash
```

源码仍以 `C:\Users\28468\Desktop\测试\AI ESP32` 为准；每次构建前先执行上面的 `robocopy` 同步到 ASCII 副本。旧的 `D:\esp_build\LVGL` 缓存指向改名前的工程，不再使用。烧录前请先退出占用 `COM3` 的 `idf.py monitor` 或其他串口终端。

## 实现要点

- OV3660 的 `sensor_fmt_rgb565` 实际配置为 BGR565（`FORMAT_CTRL00=0x61`）。`camera_service` 先把 BGR565 大端字节流交换高低字节，再交换红/蓝通道，得到 LVGL 使用的 RGB565 小端像素；`lv_conf.h` 的 `LV_COLOR_DEPTH` 为 16、`LV_COLOR_16_SWAP` 为 0。
- `fb_count = 2`、`CAMERA_GRAB_LATEST`：两个 PSRAM 帧缓冲让摄像头在推理/显示期间继续采集，下一帧等待从约 131–181 ms 降到约 5 ms；实测无手预览循环约 5.3 fps。每帧仍先 `lv_task_handler()`、`lv_refr_now()`，再把帧缓冲归还摄像头 DMA。
- 通道顺序修正后，室内画面仍略偏冷；`camera_service` 使用 OV3660 驱动内的 Sunny 白平衡预设（`set_wb_mode(1)`）补偿色温。
- 本板 OV3660 画面上下颠倒：`hmirror=0`、`vflip=1`（相对原 Freenove 参考值同时取反 180°）。方向正确后实时日志才出现 `five` 分类结果。
- ESP-DL 按官方 ESP32-S3 benchmark 使用 32 KB 指令缓存、64 KB 数据缓存、64 B 数据缓存行和 `CONFIG_SPIRAM_XIP_FROM_PSRAM=y`；本板手部检测从约 170 ms 降到约 125 ms，热身后分类约 68–70 ms。
