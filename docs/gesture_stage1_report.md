# ESP32-S3 端侧手势识别阶段记录（2026-12-23）

## 1. 今日范围

只做 ESP32-S3 端：在已跑通的 OV3660 实时预览工程上接入乐鑫官方 ESP-DL 手部检测与手势分类，完成构建、烧录、官方样张自测、实时摄像头联调和资源测量。**未改 STM32 工程，未接 UART、PID、舵机。**

## 2. 采用的开源资产

全部使用乐鑫官方 ESP-IDF 组件（未自造模型、未重写推理算子）：

| 组件 | 版本 | 用途 |
|---|---:|---|
| `espressif/esp-dl` | 3.3.17 | 官方端侧推理框架 |
| `espressif/hand_detect` | 0.2.2 | `ESPDET_PICO_224_224_HAND` 手部检测 |
| `espressif/hand_gesture_recognition` | 0.2.2 | `MOBILENETV2_0_5_S8_V1` 手势分类；依赖 `hand_detect` |

官方 `HandGestureRecognizer` 的调用方式为：`HandDetect->run(img)` 得到手部框，再把框交给 `HandGestureRecognizer->recognize(img, detections)`。本项目的外层适配在 `main/gesture/gesture_service.cpp`：按检测分数取前 3 个候选框，分别调用官方分类器，优先选择置信度 ≥ 0.50 的有效手势；只负责输入转换、候选选择、计时和输出结构体。

## 3. 代码改动摘要

- `main/idf_component.yml`：加入 `espressif/hand_gesture_recognition: "~0.2.2"`。
- `main/gesture/gesture_service.h/.cpp`：新增 ESP-DL 官方模型封装，输入为相机输出的 RGB565 小端帧（`DL_IMAGE_PIX_TYPE_RGB565LE`），不复制整帧、不新增 RGB888 大缓冲。
- `main/main.c`：逐帧手部检测；手势分类默认每 2 帧一次，首次检测到手时立即分类；打印检测/分类耗时、帧率、内存水位；把结果交给 UI。
- `main/ui/camera_ui.c/.h`：底部 `AI GESTURE` 状态栏显示类别与置信度；预览上叠加绿色手部框；未检测到手时隐藏框。
- `main/camera/camera_service.c`：`fb_count=2`、`CAMERA_GRAB_LATEST`；本板 OV3660 方向改为 `hmirror=0`、`vflip=1`。
- `sdkconfig` / `sdkconfig.defaults`：开启 `CONFIG_SPIRAM_XIP_FROM_PSRAM=y`、32 KB 指令缓存、64 KB 数据缓存、64 B 数据缓存行（对齐官方 ESP-DL S3 benchmark 配置）。
- 官方 `gesture.jpg` 的临时自测代码和图片已在最终固件前移除，最终固件不包含自测图片。

## 4. 构建与烧录

工程路径含中文，链接 ESP-DL 的预编译静态库时，链接器读不到 `managed_components/espressif__esp_new_jpeg/lib/esp32s3/libesp_new_jpeg.a`。未改官方库，改用纯 ASCII 工作副本构建：

- 源工程：`C:\Users\28468\Desktop\测试\AI ESP32`
- ASCII 工作副本：`D:\esp_src\AI_ESP32_build`
- 构建目录：`D:\esp_build\AI_ESP32_gesture_ascii2`
- 最终 app：`docs/AI_ESP32_gesture_fw.bin`
- 当前 app 大小（含 UART 跟踪输出与重设计界面）：**3,530,496 B（3.37 MiB）**，10 MiB factory 分区剩余 **66%**
- 当前固件 SHA-256：`60906F4ADC33508F9B92EA5E03D8949073E03438013C5A91893AB8E1712C0611`

烧录命令（ESP-IDF 5.5.2，COM3）：

```powershell
$env:IDF_PATH='D:\esp\v5.5.2\esp-idf'
$env:IDF_TOOLS_PATH='D:\Espressif'
$env:IDF_PYTHON_ENV_PATH='D:\Espressif\python_env\idf5.5_py3.11_env'
$env:Path="$env:IDF_PYTHON_ENV_PATH\Scripts;$env:Path"
. "$env:IDF_PATH\export.ps1"
$env:IDF_CCACHE_ENABLE='0'
Set-Location D:\esp_src\AI_ESP32_build
idf.py -B D:\esp_build\AI_ESP32_gesture_ascii2 -p COM3 --no-ccache flash
```

每次修改源工程后，先 `robocopy` 同步到 ASCII 工作副本再构建。

## 5. 官方样张自测（模型链路验证）

用官方例程的 `gesture.jpg`（512×683）在板载解码为 **RGB565LE**（与相机输入格式一致），调用官方检测/分类器。临时自测日志见 `docs/gesture_selftest_rgb565_log.txt` 和 `docs/gesture_selftest_warm_log.txt`。

| 项目 | 结果 |
|---|---|
| JPEG 解码为 RGB565LE | 约 95–100 ms |
| 手部检测首次（含模型加载） | 约 290–389 ms |
| 检测结果 | 1 只手，框 `[113,292,177,417]`，检测分数 0.818 |
| 首次分类（含分类模型加载） | 约 159–252 ms |
| 分类热身复测 | **约 67–70 ms** |
| 分类结果 | **`one`，置信度 1.0000** |

结论：官方模型、RGB565LE 输入路径和分类器调用正确；模型可以在本板内存条件下运行。相机实时帧与样张共用同一 RGB565LE 路径，后续实时结果差异来自场景/手型/方向/模型泛化，不是模型完全没跑起来。

## 6. 最终固件实测（无手场景，清理自测后）

日志：`docs/gesture_boot_clean.log`。本段数据为最终干净固件（没有自测图片/代码）刚烧录复位后采集。

| 指标 | 实测 |
|---|---|
| 启动后首次 AI 推理（含模型加载） | 282 ms |
| 稳态手部检测（无手帧也执行） | **125 ms** |
| 稳态无手预览循环 | **5.3 fps** |
| 平均取帧等待 | **5 ms**（`fb_count=2`、`CAMERA_GRAB_LATEST` 生效） |
| LVGL 刷新 + SPI 输出 | 55 ms |
| 有手/有分类窗口 | 约 4.4–5.1 fps（分类每 2 帧一次） |

### 内存水位（最终干净固件）

| 阶段 | 内部 RAM 空闲 | 最大连续块 | PSRAM 空闲 |
|---|---:|---:|---:|
| 显示初始化后、摄像头前 | 190,831 B | 131,072 B | 5,085,856 B |
| 摄像头初始化后 | 154,659 B | 102,400 B | 4,777,388 B |
| 手势对象创建后 | 154,599 B | 102,400 B | 4,777,388 B |
| 首次 AI 推理后（模型已加载） | **126,287 B** | **31,744 B** | **4,362,156 B** |

说明：PSRAM 中两个摄像头帧缓冲各 153,600 B；模型加载和 XIP/缓存配置也会占用 PSRAM。最终固件连续运行稳定，无重启或内存分配错误。

## 7. 实时手势测试（官方模型在本板场景的准确率）

日志：`docs/gesture_live_test_after_orientation.log`。

### 已修正的问题

- 用户反馈 TFT 预览上下颠倒。将 OV3660 的 `hmirror/vflip` 从 `1/0` 改为 `0/1`（相当于整体旋转 180°），用户确认画面正立。
- 方向修正前分类几乎全是 `no_hand/no_gesture`；方向修正后出现了真实手势 `five`。

### 实时结果（第一轮，单候选框版本）

- 用户依次出示 `one`（食指）和 `five`（五指张开），手在 40–60 cm 内，保持约数秒。
- **`five` 在连续几帧中识别到：91%、64%、32%**；随后回到 `no_hand`。说明官方模型对五指能产生有效分类，但置信度不稳定。
- **`one` 未在日志中稳定命中**；同一时间段分类器大量输出 `no_hand`（有时 100%）或 `no_gesture`（约 57%–94%）。
- 手部检测框有时置信度只有 0.27–0.38（官方默认检测阈值 0.25），存在低置信度误检；部分高置信度框（0.82）也被分成 `no_hand/no_gesture`。

### 实时结果（第二轮，多候选框版本）

日志：`docs/gesture_live_test_multidet.log`。此版本对前 3 个手部候选框分别分类，优先选择置信度 ≥ 0.50 的有效手势。

- 用户确认 **2、3、4、5 识别都比较好**，其中日志里 `five` 连续多帧达到 **87%、99%、100%、100%、100%、100%、100%**。
- `one` 仍然不稳定，但已出现一次有效命中：**`one` 85%**（手部检测分数 0.82，框 `(107,28 134x210)`）；随后同一只手又被分成 `no_hand`（44%～98%）。
- 本段日志中所有手部检测均为 `dets=1`，因此多候选框选择并未改变本轮结果；`one` 的改善主要来自用户重新调整手势姿态。根因仍是官方模型的 `one` 类对本人的手型/角度泛化不足。
- 有手/有分类窗口实测约 **4.6–5.1 fps**，手部检测约 124–127 ms，分类约 68–70 ms。

### 当前判断

ESP32-S3 端 TinyML 手势识别链路已经打通：官方模型可加载、可实时运行、可检测手、可输出手势类别，帧率和内存满足继续联调。**但官方预训练模型对本板真实场景的泛化准确率不够，不能宣称已完成可靠的实时手势识别。**

建议下一步重点补采 `one` 与 `no_gesture` 的板载同域数据（不是仅用手机随意拍几张），对官方 MobileNetV2-0.5 分类模型做定向微调/量化替换；在此之前可加时序投票减少 `no_hand/no_gesture` 抖动，但不能解决 `one` 泛化不足的根本问题。

## 8. 今日未做 / 后续

- 未改 STM32 工程、未接 UART、未做 PID/舵机控制（按用户要求留到后续）。
- 已采集 104 张板载 `one` 帧，用户确认 `#001–#096` 可用，并训练/量化了轻量 `one` 校验模型（见第 10 节）；尚未采集真实 `no_gesture` 反例，也未对最终固件再次做用户实时复测。
- 未实现长时间稳定性（>数分钟）和完整准确率统计。
- 后续建议：对最终固件复测实时 `one/2/3/4/5/ok`，补充真实 `no_gesture` 测试集；确认误触发率后再做 ESP32→STM32 联调。

## 9. 日志文件

| 文件 | 内容 |
|---|---|
| `docs/gesture_boot_clean.log` | 最终多候选固件启动、首次推理、内存与 5.3 fps 稳态日志 |
| `docs/gesture_selftest_rgb565_log.txt` | 官方 gesture.jpg 的 RGB565LE 自测（缓存调优前） |
| `docs/gesture_selftest_warm_log.txt` | 官方样张自测、热身后分类耗时、缓存调优后 |
| `docs/gesture_live_test_after_orientation.log` | 方向修正后用户出示 one/five 的完整实时日志 |
| `docs/gesture_live_test_multidet.log` | 多候选框版本的实时 one/five 日志：five 连续 87%～100%，one 85% 一次 |
| `docs/gesture_verifier_boot.log` | 加载自训练校验模型的最终固件启动、内存与帧率日志 |
| `docs/gesture_verifier_embedded_test.log` | 最终固件在 6 张代表性 one 帧上完整推理，6/6 被校验模型恢复为 one |
| `docs/AI_ESP32_gesture_fw.bin` | 当前已烧录固件（官方 top11 + one 校验兜底 + UART 跟踪输出 + 重设计 TFT 界面，3,530,496 B） |
| `docs/ui_redesign_boot.log` | 重设计界面最终固件（SHA-256 `60906F…`）复位启动与 24 s 稳态日志：LCD/相机/AI 正常、UART 双向收发、约 5.4 fps |
| `docs/ui_redesign_live_no_hand.log` | 重设计固件独立 82.7 s（设备运行 37～120 s）无手稳态日志：无复位/错误，UART `tx=608 rx=607 crc_err=0 format_err=0`；接在 24 s 复位日志之后，合计覆盖上电后约 120 s |

## 10. 板载数据训练与 `one` 校验模型（用户确认数据后补充）

- 用户审阅确认 `#001–#096` 共 96 张板载 `one` 帧可用；`#097–#104` 不作为正样本。
- 从 96 张可用帧中按检测框裁剪，额外加 10% 边距并缩放到 128×128。按源帧划分：1–76 训练、77–96 验证；同一源帧产生的增强/负样本不跨集合。
- 负样本包含：与手势框不重叠的背景裁剪、手部框偏移造成的部分手/不完整裁剪、用户未选用的 8 张帧。真实 `no_gesture` 负样本仍缺失，因此目前指标是合成/困难负样本上的结果。
- 模型为自训练轻量 CNN（79,586 参数，4 层 Conv-BN-ReLU-MaxPool + GAP + 2 类输出），输入 128×128 RGB，ImageNet mean/std 预处理。
- FP32 验证：阳性召回 1.000（20/20）；合成负样本特异度 0.877。INT8（ESP-PPQ w8a8）验证：阳性召回 1.000，负特异度 0.822，平衡准确率 0.911；阈值扫描后选择 0.50（阳性召回仍 1.000）。
- 量化文件 `main/gesture/one_verifier_cnn.espdl` 139,024 B。只在官方分类器输出为 `no_hand/no_gesture/unknown` 或有效类别分数低于 0.50 时运行；校验概率 ≥ 0.50 时把结果覆盖为 `one`。
- 最终固件在 ESP32-S3 上对 6 张代表性保存帧执行完整链路：`#011` 0.874、`#027` 0.547、`#078` 0.706、`#006` 0.693、`#020` 0.928、`#007` 0.731，**6/6 最终手势均为 `one`**；校验模型耗时约 63 ms。
- 最终固件内存/性能：无手 5.3 fps；手部检测约 125 ms、官方分类约 71 ms、校验模型约 63 ms（仅触发时）；内部 RAM 空闲 107,183 B、最大连续块 31,744 B，PSRAM 空闲 3,466,240 B。
- **边界**：实测验证的是已保存的 96 张近似静态帧及 6 张嵌入式端到端；未验证真实自然放松手型 `no_gesture` 的误触发率，也未让用户对最终固件重新实时比画。训练脚本/ONNX/量化文件保存在 `手势数据集/training/`，审阅图册/CSV 在 `手势数据集/review/`。

## 11. UART 跟踪输出与双向链路（2026-12-24）

- 新增 `main/uart/gesture_uart.c/.h`，ESP32-S3 使用 UART1，115200 8N1，3.3 V TTL：GPIO1=TX→STM32 RX，GPIO2=RX←STM32 TX，两板共地。选择非 Strapping、非摄像头/TFT 占用的 GPIO1/2；GPIO2 兼板载 LED，RX 空闲高可能点亮 LED。
- 上行跟踪帧固定 36 B：`A5 5A`、版本、类型、FLAGS、GESTURE_ID/CONF、HAND_SCORE、SEQ、CENTER_X/Y、带符号 OFFSET_X/Y（‰）、框宽高、320×240、目标160/120、毫秒时间戳、CRC16/CCITT-FALSE。中心 `(box_x+box_w/2, box_y+box_h/2)`；`OFFSET_X=(cx-160)*1000/160`，`OFFSET_Y=(cy-120)*1000/120`，右/下为正，供 STM32 直接做 PD/PID 回中。
- 每帧发送（包括无手帧 `HAND_VALID=0`）；约每 500 ms 无帧时发心跳；FLAGS 包含 `HAND_VALID/GESTURE_VALID/VERIFIER_USED/HAND_CENTERED`。
- 下行 LINK 帧固定 12 B：READY/TRACKING_ENABLE/ESTOP 标志、COMMAND、ACK_SEQ、STM32 毫秒低 16 位、CRC16；ESP32 主循环非阻塞轮询解析并统计 RX/CRC/格式错误。
- 协议说明：[gesture_uart_protocol.md](gesture_uart_protocol.md)，含接线、字段表、坐标公式、CRC、A~G 实例帧、STM32 HAL/USART2 接收建议和控制方向标定。
- 后续在板子重新枚举为 COM3 后已完成实机验证：UART 版及其上的重设计界面均编译通过并烧录，esptool 回读 Hash verified；复位日志出现首帧 `UART TX tracking: flags=0x00 center=(0,0) ... target=(160,120)`，并持续收到 STM32 的合法 12 B 下行帧（`UART RX: ack_seq=... flags=0x01 cmd=0`）。最终固件复位后 24 s 日志累计 `tx=132 rx=131 crc_err=0 format_err=0 last_ack=130`；随后独立抓取覆盖设备运行 37～120 s（82.7 s），累计 `tx=608 rx=607 crc_err=0 format_err=0`。STM32 的 `flags=0x01` 只表示 READY，跟踪输出仍按当前命令状态上报；ESP32 侧本轮未修改 STM32 工程或 PID/舵机代码。

## 12. TFT 界面重设计（2026-12-24 下午）

- 目标：保持上方摄像头露出的 **296×222** 取景区域尺寸不变（仍位于 `(12,68)`），重排其余区域，并修掉四个取景角标中方向弄反的问题。
- 头部：青绿渐变摄像机徽标 + `Vision Pilot / GESTURE GIMBAL` 标题，右侧 `LIVE / OFFLINE / ERROR` 状态胶囊随摄像头状态动态换色并整体居中；下方细分隔线。
- 取景层：移除旧九宫格和四组 L 形细条，改为中央青绿十字准星 + 四枚实心三角形角标。四枚角标分别采样/抗锯齿生成，**左上 ◤、右上 ◥、左下 ◣、右下 ◢**：直角各贴自己的外侧取景角，斜边朝向画面中心，左右/上下均镜像。8-bit alpha 蒙版由 LVGL 以同一强调色渲染，不复制同一方向图。
- `GESTURE` 结果卡（y=300，296×90）：大号类别名（短类别 32 px、`NO GESTURE`/`DISLIKE` 等长名称自动 22 px）+ 右上置信度百分比 + 底部 5 px 进度条。有效手势用白色/青绿；检测到手但非有效手势用柔和蓝灰并切换灰色进度条；无手为 `NO HAND`、`--`、进度 0。
- 底部遥测卡（y=402，296×66）：三列只读数据 `HAND SCORE`、`OFFSET X`、`OFFSET Y`。X/Y 是检测框中心相对 `(160,120)` 的像素误差，右/下为正，与 UART 上报使用同一框中心口径（UART 为 ‰，屏幕为 px）；无手时为 `--`。移除了原来没有功能的 Gallery/Capture/Settings 三个圆形占位控件。
- 数据/性能：`camera_ui_gesture_result_t` 增加 `hand_score`，`main.c` 传入 `ai_result.hand_score`；UI 对名称/百分比/数值做缓存，仅变化时写 LVGL。最终固件启动后内部 RAM 空闲 `183,963 B`、首次 AI 推理后 `101,043 B`、最大连续块 `31,744 B`、PSRAM 空闲 `3,455,700 B`；比旧 UI 首次 AI 后内部 RAM 少约 2.1 KB（四个 alpha 蒙版共 1,936 B）。无手稳态 **5.4 fps**，LVGL 刷新+SPI **52 ms**（旧 55 ms），未观察到新增错误。
- PC 离屏验证：用同一份 LVGL 8.4 配置和重设计 `camera_ui.c` 渲染了 offline / error / no-hand / one / three / dislike / no_gesture 七种状态；对四个角标的实际输出像素逐角检查，方向为 ◤◥◣◢ 且上下左右镜像。`docs/camera_ui_live_hostrender.png` 使用板载采集的 `手势数据集/raw/one/one_000008.jpg` 真帧（320×240，原元数据 `hand_score=0.731`、框 78,121,121,119）作背景，分类分数 `92%` 是排版示例注入值，不是本轮实时识别成绩；`camera_ui_preview.png` 和 `camera_ui_error_hostrender.png` 为离线/错误状态离屏图，均非屏幕实拍。
- 实机结果：最终二进制已烧录 COM3，OV3660 正常出帧 320×240、LCD 初始化保留、AI 服务正常、UART 双向链路持续正常；复位后 24 s 日志与随后 82.7 s 独立日志（设备运行 37～120 s）均无复位/崩溃/错误。**两个抓日志窗口内无人手入镜（`classify 0 frames`），因此新结果卡在真机上的挥手动态尚未复测；其有效手势状态由主机 LVGL 渲染验证。**
