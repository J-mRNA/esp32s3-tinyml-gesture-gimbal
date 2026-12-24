# ESP32-S3 + OV3660 → ILI9488 实时预览与端侧手势识别

ESP-IDF 5.5.2 + ESP32-S3（Freenove ESP32-S3 WROOM，8 MB PSRAM）+ OV3660 + ILI9488 SPI LCD（320 × 480，竖屏）+ LVGL 8.4。

> 编译、烧录、引脚和摄像头调试的经验与排障步骤见 [ESP32 踩坑指南](../文档资料/01_开发指南/ESP32踩坑指南.md)。

## 端侧手势识别（TinyML / ESP-DL，2026-12-23）

- 复用乐鑫官方组件：`espressif/esp-dl` 3.3.17、`espressif/hand_detect` 0.2.2、`espressif/hand_gesture_recognition` 0.2.2；官方手部检测和官方 MobileNetV2-0.5 手势分类是主链路。
- `main/gesture/gesture_service.cpp` 把相机 RGB565LE 帧直接送入官方 `HandDetect`，对候选框运行官方 `MobileNetV2` 输出 11 类概率，优先选择置信度 ≥ 0.50 的有效手势；手部检测逐帧执行，手势分类默认每 2 帧执行一次（首次检测到手时立即分类）。2026-12-24 下午起，位置框先经过双阈值轨迹状态机，手势分类只负责标签、不会改选云台目标框，见“手部追踪连续性增强”。
- **自训练 `one` 校验兜底**：官方分类器把用户 `one` 误判成 `no_hand/no_gesture` 时，对同一裁剪框运行自训练的轻量 CNN（79,586 参数，PyTorch 训练，ESP-PPQ `w8a8` 量化为 139,024 B `.espdl`）。验证集正样本召回 100%、合成负样本特异度 82.2%，阈值 0.50；命中时覆盖为 `one`，置信度为校验模型概率。模型文件为 `main/gesture/one_verifier_cnn.espdl`，训练/量化脚本和数据在 `手势数据集/training`。
- TFT 预览上叠加青绿色手部框与中央准星，下方 `GESTURE` 结果卡用大号文字显示类别和置信度，底部遥测卡显示 `HAND SCORE / OFFSET X / OFFSET Y`；类别为官方 11 类：`one/two/three/four/five/like/ok/no_gesture/call/dislike/no_hand`。界面布局见下方“TFT 界面重设计”。
- 官方 `gesture.jpg` 本板自测通过：`one`，置信度 1.0000；稳态手部检测约 125 ms、官方分类约 71 ms、校验模型约 63 ms。旧版无手预览约 5.3 fps；重设计 + 轨迹增强后无手稳态约 **5.4 fps**，LVGL 渲染+SPI 约 **52 ms**，首次 AI 后内部 RAM 空闲 **100,815 B**、最大连续块 31,744 B、PSRAM 空闲 3,455,144 B。
- **实测结果**：用户确认 2/3/4/5 识别较好、`five` 连续 87%～100%，并确认 104 张板载 `one` 帧中 `#001–#096` 可用。对其中 6 张代表性帧在 ESP32 上跑完整官方检测+分类+校验链路，6/6 均由校验模型覆盖为 `one`（概率 0.547～0.928）。尚未由用户再次实时复测 `one`。

## UART 跟踪输出（ESP32 → STM32，2026-12-24）

- ESP32-S3 使用 **UART1 / 115200 8N1 / 3.3 V TTL**：`GPIO1=TX→STM32 RX`，`GPIO2=RX←STM32 TX`，两板共地；建议 STM32F103RCT6 用 USART2（PA3 RX / PA2 TX），避开板载 CH340 的 USART1。
- 每帧发送 36 字节固定二进制帧：帧头 `A5 5A`、版本/类型、标志、手势 ID/置信度、手部检测分数、序号、**手部框中心 `center_x/center_y`**、**相对画面中心的归一化偏差 `offset_x/offset_y`（‰，右/下为正）**、框宽高、图像 320×240、目标中心 160/120、毫秒时间戳、CRC16-CCITT-FALSE。
- 有手即使没有有效手势也发位置；锁定后单/两帧漏检发 `HAND_VALID=1 + HAND_COASTING=1` 的短时保持框；保持期满才发 `HAND_VALID=0`；摄像头/推理无帧时约每 500 ms 发心跳。STM32 用偏差做 PD/PID，驱动云台让手部框中心回到 `(160,120)`。
- 同时实现 STM32→ESP32 的 12 字节 LINK 下行解析（ACK_SEQ、READY/TRACKING_ENABLE/ESTOP、COMMAND、STM32 毫秒计数）。
- 完整字段、FLAGS、坐标公式、CRC、接线、STM32 接收建议和实例帧见 [docs/gesture_uart_protocol.md](docs/gesture_uart_protocol.md)。
- 实机已烧录并验证：复位后打印首帧 `UART TX tracking ... target=(160,120)`，并持续收到 STM32 的合法下行 ACK（菜单开 Track 时会额外发一帧 `flags=0x03 cmd=1`）。早期自动 ACK 固定 READY，2026-12-24 已修正为保留最近一次 `TRACKING_ENABLE` 位，详见下方“摄像头参数菜单与掉电保存”。STM32 侧源码位于相邻的 `AI STM32/test/Core/Src/Track.c`；其 COAST 继续控制、重新捕获首帧 D 项归零已同步实现。

## 当前功能

- 上电后自动初始化 OV3660，输出 **QVGA（320 × 240）BGR565** 帧到 PSRAM，转换为 RGB565 后实时显示在界面上方的 **296×222** 取景窗口内（仍位于 `(12,68)`，居中裁切，尺寸保持重设计前不变）。
- 初始化成功且收到第一帧后，右上状态胶囊显示 `LIVE`；摄像头初始化失败或取帧失败时切换到 `ERROR` 并显示红色提示，未出帧时为琥珀色 `OFFLINE` 占位。
- 重设计界面 + 轨迹增强后的最终固件在无手场景下稳定运行：**5.4 fps**（20 MHz XCLK，取帧等待约 5 ms，检测约 125 ms，LVGL 刷新与 SPI 输出约 52 ms）。见 [docs/hand_tracker_final_boot.log](docs/hand_tracker_final_boot.log)。
- 界面为纯状态显示，不包含需要点击的拍照/录像/相册/设置控件；下部的概率、偏移数值会随识别结果自动刷新。

### TFT 界面重设计（2026-12-24）

- **头部**：青绿渐变摄像机徽标、`Vision Pilot` / `GESTURE GIMBAL` 标题、右侧随状态变色的 `LIVE / OFFLINE / ERROR` 胶囊和细分隔线。
- **取景窗**：尺寸和位置不变；去掉旧九宫格和 L 形细条，改成青绿中央准星 + 四个实心三角形角标。四枚角标分别为 **左上 ◤、右上 ◥、左下 ◣、右下 ◢**，直角各贴自己的外侧取景角、斜边朝画面中心，左右和上下均镜像；每个角标用 8-bit alpha 蒙版做边缘抗锯齿，不是把同一张三角形复制四次。
- **GESTURE 结果卡**（y=300）：大号类别名、右对齐置信度 `%`、底部进度条。有效手势使用白色/青绿；检测到手但没有有效手势（如 `NO GESTURE`）为柔和蓝灰 + 灰色条；无手为 `NO HAND` 和 `--`。
- **遥测卡**（y=402）：`HAND SCORE`（手部检测分数）、`OFFSET X`、`OFFSET Y`（框中心相对 `160,120` 的像素误差，右/下为正；无手时 `--`）。旧 Gallery/Capture/Settings 视觉占位按钮已全部移除。

离屏设计预览（由同一份 `camera_ui.c` 在 PC LVGL 8.4 上渲染，**不是屏幕实拍**）：

- `LIVE` + 有效手势 `ONE 92%`：[docs/camera_ui_live_hostrender.png](docs/camera_ui_live_hostrender.png)。取景画面用板载采集的 `手势数据集/raw/one/one_000008.jpg` 真帧；`HAND SCORE 73%`、框 `(78,121,121×119)` 来自该帧元数据，分类分数 `92%` 是排版示例注入值，不是本轮识别成绩。
- `OFFLINE` 占位：[docs/camera_ui_preview.png](docs/camera_ui_preview.png)。
- `ERROR` 占位：[docs/camera_ui_error_hostrender.png](docs/camera_ui_error_hostrender.png)。
- 界面重设计阶段日志：[docs/ui_redesign_boot.log](docs/ui_redesign_boot.log)。加入轨迹增强后的阶段固件为 `3,533,712 B`，SHA-256 `2782B4F74CB55FCE2A5983D6069FAC519FAA9928D0009C1DDE8DED64FBFF9C39`，该阶段日志 [docs/hand_tracker_final_boot.log](docs/hand_tracker_final_boot.log)。加入摄像头参数菜单与 NVS 保存后的当前最终固件见下方“摄像头参数菜单与掉电保存”。

## 手部追踪连续性增强（2026-12-24 下午）

问题不是手真的频繁离开，而是单帧手部检测分数在默认 0.25 阈值附近抖动：历史上 `30.45～35.93 s` 约 5.5 s 内出现 5 次 `Hand detected` / 5 次 `Hand lost`，有的只检出 190～200 ms（约一帧）。旧逻辑任何一帧 `hand_found=false` 就立即发 `HAND_VALID=0`，STM32 `Track.c` 又立即冻结并清 D，所以每次漏一帧云台就顿一下。官方 `HandDetect` 默认阈值 0.25；本轮只用其公开 `set_score_thr()`，未改官方组件源码。

### 实现

- 新增纯 C 轨迹模块 `main/tracking/hand_tracker.c/.h`：`SEARCH → ACQUIRING → TRACKING → COASTING → SEARCH`，零动态内存。
- 官方检测器原始阈值 `0.15`。新起轨：一帧 ≥ `0.45` 直接锁定；否则需连续两帧 ≥ `0.22` 且框中心/尺寸相容。续轨：候选 ≥ `0.15`、中心距离 ≤ `0.85×max(宽,高)+24 px`、宽高比 `0.4..2.5`；优先与上一框 IoU ≥ 0.05 的最高重叠候选，其次最近中心。这样弱候选能续已有轨迹，但不会让远离目标或过小的误检框把云台带走。
- 短时保持：锁定后连续漏检第 1～2 帧输出最后实测框，`HAND_VALID=1、HAND_COASTING=1、GESTURE_VALID=0`；第 3 个连续漏检帧正式 `LOST`，发 `HAND_VALID=0`。5.4 fps 下从最后实测到失锁约 0.55 s，保持阶段约 0.37 s。
- 位置/手势解耦：轨迹框只由检测候选和轨迹决定；分类以轨迹框为主，其他前 3 候选只用于标签兜底，不再用分类候选覆盖位置框；COAST 帧不分类、不产生新的 `GESTURE_VALID`。STM32 位置环仍只看 `HAND_VALID`，不需要把任意手/拳头认成 `one/five` 才跟踪。
- UART 新增兼容位 `FLAGS.bit4 = HAND_COASTING`（帧长、VER=1 不变），协议已更新：[docs/gesture_uart_protocol.md](docs/gesture_uart_protocol.md)。STM32 端 `Track.c`：`HAND_VALID=1 && HAND_COASTING=1` 仍走正常 PD；只有 `HAND_VALID=0` 才冻结。进入冻结/断链后首次重获，将 `_ex_prev=_ey_prev=当前误差`（`_rearm_derivative`），首帧只走 P，下一拍恢复 D，避免微分项突跳。

### 实测结果（2026-12-24）

- 主机单元测试：ESP32 `tests/host/test_hand_tracker.c` 7 项全过（强/弱起轨、两帧保持、低分续轨、远/小框拒绝、COAST 中重获、孤立弱候选不锁定）；STM32 `tests/host/test_track.c` 直接编译真实 `Track.c`，8 项全过（首帧仅 P、COAST 继续、无手冻结、重获无 D 突踢、超时恢复等）。
- ESP32 实机连续握拳/移动测试（[docs/hand_tracker_live_continuous.log](docs/hand_tracker_live_continuous.log)，调参版逐帧 trace，设备运行 30.2～71.6 s 区间）：锁定输出共 **163 帧 = 158 帧实测 + 5 帧 COAST**；期间 **3 次单帧漏检都由 1 帧 COAST 接回**（`t=30894/44834/51504 ms`），无锁定期间的失锁；`t=71434 ms` 手移出后保持 2 帧，`t=71814 ms` 正常报告 `Hand lost`。实测帧里 10 帧原始手部分数低于 0.25（9 帧 `0.18`、1 帧 `0.22`）仍被低阈值续上；而 `t=21964 ms` 一个 `17×16 @ 0.15` 小误检被尺寸/位置门限拒绝（[docs/hand_tracker_live_acquire.log](docs/hand_tracker_live_acquire.log) 中可见起轨、COAST、误检拒绝）。
- 连续有效跟踪期间中心相邻帧位移（测量间隔 ≤500 ms）均值 9.6 px、中位 6.1 px、最大 53.2 px，无 >60 px 的中心跳变；定位未中断。
- 最终定版固件关闭逐帧 trace（仅留起轨/COAST/重获/失锁事件、每 5 s 计数）。无手稳态 5.4 fps、render 52 ms；首次 AI 后内部 RAM 空闲 `100,815 B`、最大连续块 `31,744 B`、PSRAM `3,455,144 B`（比界面版多占约 228 B 内部 RAM）。最终 boot 日志见 [docs/hand_tracker_final_boot.log](docs/hand_tracker_final_boot.log)。
- **未覆盖/边界**：实机测试中手势标签多为 `no_gesture`（握拳），跟踪位置仍持续更新，符合“位置与分类解耦”。抓日志期间 STM32 的菜单 Track 未打开（自动 ACK 恒为 `READY 0x01`，未见菜单发送的 `flags=0x03 cmd=1`），所以舵机实际机械跟随的体感、以及串口上 `HAND_COASTING` 帧被 STM32 控制环消费的动态未在本轮直接观测；两端代码与真实 `Track.c` 主机行为测试通过，待用户打开 Track 后做最终机械验证。本轮没有加入卡尔曼/One-Euro 平滑，也没有重训模型；中心轨迹仍有框抖动可作下一阶段优化。

## 摄像头参数菜单与掉电保存（2026-12-24）

STM32 OLED 首页新增与“设置 / 数据监测 / 通信 / 关于设备”同级的 **摄像头** 图标入口（不再放在设置二级菜单），可调曝光/增益、色彩/白平衡和方向共 12 项 OV3660 参数；完整按键说明、默认值表和实现细节见 [AI STM32/test/docs/CAMERA_SETTINGS.md](../AI%20STM32/test/docs/CAMERA_SETTINGS.md)。

- **ESP32 参数模型**：新增 `main/camera/camera_config.c/.h`（与 STM32 共用、字节一致的纯 C 模型）。可调：亮度 `-3..3`（默认 `+1`）、对比度 `-3..3`（默认 `0`）、饱和度 `-4..4`（默认 `0`）、曝光补偿 `-5..5`（默认 `-3`）、手动曝光值 `0..1200`、增益值 `0..64`、白平衡预设 `0..4`（默认 `1` Sunny），以及自动曝光/自动增益/白平衡开关/水平镜像/垂直翻转 5 个开关。默认值取改造前原固件基线；手动曝光/增益仅在对应自动模式关闭时写寄存器。
- **NVS 掉电保存**：用户配置写入 ESP32 内部 Flash 的 `nvs` 分区（命名空间 `cam_cfg`、键 `user_cfg`，含 magic/版本/范围校验）。数值编辑器里的 `SET` 仅实时预览、不擦写 Flash；按“确定”才 `SAVE` 并 `nvs_commit`，写失败返回错误且不清除 `DIRTY`。上电先按默认基线出图，再加载合法 NVS 用户配置。点“恢复默认配置”会恢复内置基线**并持久化**，下次重启仍保持默认。
- **双向 UART 扩展**：新增 36B `TYPE=0x03` 摄像头状态（即时应答 + 约 500ms 周期广播）和 36B `TYPE=0x20` 摄像头请求（GET/SET/SAVE/RESET_DEFAULT），沿用 `VER=0x01` 与 CRC16；原 12B LINK、36B 跟踪帧不变。STM32 对 `SAVE/RESET` 以同一 `REQ_SEQ` 每 250ms 重发（最多 1 首发 + 5 重发），ESP32 队列/执行层去重，避免重复写 NVS。摄像头状态进独立邮箱，不刷新跟踪帧年龄，不影响 `Track`。
- **顺手修正自动 ACK**：STM32 自动 LINK ACK 现保留最近一次手动 `TRACKING_ENABLE` 位，避免菜单打开 Track 后被下一帧自动 ACK 的固定 `0x01` 覆盖；自动 ACK 的 `COMMAND` 仍为 0，不重复触发动作。
- **当前最终固件**：app **3,556,816 B**，SHA-256 `C71088EE1F6183F746D8F7DE8696975F5EFE2546FD2FF03C87521AB83C2870B4`；已 `idf.py flash COM3` 烧录并 Hash verified。正常启动日志 [docs/camera_settings_boot.log](docs/camera_settings_boot.log)：OV3660 320×240、LCD 初始化与 TFT 预览保留，稳态 **5.4 fps / render 52 ms**，首次 AI 后内部 RAM 空闲约 `99 KB`、PSRAM 空闲约 `3.38 MB`，UART `tx_err=0 crc_err=0 format_err=0`。
- **真机 NVS 断电恢复验证**：用临时 STM32 自动联调固件经真实串口操作 ESP32 正式固件，并通过两次真实 ESP32 硬复位验证：预览 `亮度=2/对比度=1` → 保存 → **重启仍为 2/1**（日志 `Loaded camera user profile from NVS (custom=1)`）→ 恢复默认 → **再次重启仍为默认**（`custom=0`），最终 `pass_bits=0x3F`、`error_code=0`；三次启动均正常出图。原始串口记录 [docs/camera_nvs_hardware_e2e.log](docs/camera_nvs_hardware_e2e.log)。测试后 STM32 已刷回正式菜单固件，当前板上运行正式版本。
- **验证边界**：物理按键未由我隔空按压；三键交互由主机链接真实 KK_UI/KK_OLED/`kk_ui_app.c`/`CamSettings.c` 的输入仿真覆盖，板载 OLED 显存确认在刷新（`oled_initialized=1`、非零像素 1,138 个）。实际按键手感和 TFT 画面的主观观感仍需你现场确认。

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
| `main/ui/camera_ui.h` / `.c` | 纯视图层：Vision Pilot 头部、296×222 取景窗与抗锯齿三角形角标、GESTURE 结果卡、遥测卡；不访问摄像头或 GPIO |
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
