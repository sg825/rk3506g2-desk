# RK3506G2 Desk

**一块 6.2 英寸横屏桌面终端。** 单个 USB-C 接口输入 5 V 并连接电脑，板上运行嵌入式 Linux 与 LVGL。可以把它放在键盘旁显示翻页时钟、电脑负载或音乐信息，也可以通过触摸和三枚侧键独立操作。

[嘉立创 EDA 原生工程](hardware/easyeda/RK3506G2_USB5V_RevF_KeepB.epro2)　·　[KiCad 工程](hardware/kicad/RK3506G2.kicad_pro)　·　[物料清单](hardware/data/bom.csv)　·　[接线查询](docs/wiring.html)　·　[外壳打印](mechanical/README.md)　·　[软件编译](software/board/README.md)

![RK3506G2 Desk 横屏外壳与独立支脚，表盘为示意](docs/front.png)

*方案一的 CAD 渲染。屏幕数字为示意，工程没有附带个人桌面截图。*

> **工程状态**　这是单口 5 V 版的设计与源码发布。旧双口样机曾验证显示、触控和若干应用，不能据此认定新板完成整机验证。首次制板前请阅读 [硬件复核项](hardware/README.md)；首次刷写前请准备与实际容量匹配的分区和恢复方案。

## 第一次打开

| 想做什么 | 从哪里开始 |
| --- | --- |
| 保留原来的电路排版继续修改 | 下载 [原生 .epro2](hardware/easyeda/RK3506G2_USB5V_RevF_KeepB.epro2)，在嘉立创 EDA 专业版中导入为新工程。先读 [原生副本的差异](hardware/easyeda/README.md) |
| 使用 KiCad 修改 | 下载整个仓库，用 KiCad 10 打开 [项目](hardware/kicad/RK3506G2.kicad_pro)，进入 PCB 后按 **B** 重铺铜。修改符号库前先按说明生成本地库 |
| 查接口或追踪网络 | 下载 [wiring.html](docs/wiring.html) 后用浏览器本地打开。点位号查看所有脚，点网络名查看相连器件与走线。也可浏览 [917 个引脚的表格](hardware/data/pins.csv) |
| 打印方案一 | 先打印 [校准块](mechanical/3MF/Gauge.3mf)，再打印 [屏框与背板](mechanical/3MF/Desk_1_Frame.3mf) 和 [后舱与支脚](mechanical/3MF/Desk_2_Pod_and_feet.3mf) |
| 先试软件 | 在 Linux 或 WSL 上运行下面的主机测试，不需要开发板。制作完整镜像需要自己准备 SDK、面板资料与目标依赖 |

## 硬件

| 模块 | 设计与接口 |
| --- | --- |
| 主板 | U901 RK3506G2，70 × 60 mm，四层，R2，无螺钉安装孔。218 个位号，216 个默认装配 |
| 存储 | **eMMC 颗粒支持 256 MB～8 GB，4 bit 数据总线**。BOM 选用 U902 KLM8G1GETF-B041，8 GB |
| 单口供电与数据 | USB6，设计输入为能提供 5 V / 3 A 的 USB-C 电脑口，USB 2.0 走 USB0。没有 PD 高压请求。主机供电能力和数据线规格均需实测 |
| 屏幕 | HD62002C40-V1，GC9503 系列，双通道 MIPI DSI，显示区 360 × 960，横屏逻辑尺寸 960 × 360。J801 为 40 pin、0.5 mm 间距、下接触 |
| 触摸与背光 | GT911，触摸供电和逻辑为 3.3 V。屏幕 IOVCC 为 1.8 V、VCC 为 3.3 V。TPS61165 背光恒流控制，屏规格标称 9 V / 80 mA |
| 无线 | U951 EWM103-WF8723DU，板内 USB1 主机口，U952 控制 WLAN_3V3，J951 外接天线 |
| 音频 | SAI3 数字音频，MIC1001 INMP441 底部进音，U1001 MAX98357A，J1001 为扬声器差分输出 |
| 人机与调试 | 三枚侧键、三个维护按键、UART0、LED1 电源指示灯。当前单口板 BOM 不含 WS2812 灯带 |
| 外壳 | 196 × 86 × 26.8 mm 壳身，独立深浅脚座，后倾约 14°，玻璃 162.51 × 67.90 mm |

### 4 bit eMMC 与容量选择

[U902 引脚记录](hardware/data/pins.csv) 中仅 **DAT0、DAT1、DAT2、DAT3** 接入 RK3506G2。DAT4 只接 R907，高位 DAT5～DAT7 的三处未连接是这个 4 bit 设计的预期状态。排查启动时先看 CLK、CMD、DAT0～DAT3 和电源。无需为了消除高位提示而把总线改成 8 bit。

| 信号 | U901 | U902 | 板上测点 |
| --- | ---: | --- | --- |
| CLK | 37 | M6 | R901.2 |
| CMD | 38 | M5 | R902.2 |
| DAT0 | 36 | A3 | R903.2 |
| DAT1 | 35 | A4 | R904.2 |
| DAT2 | 41 | A5 | R905.2 |
| DAT3 | 40 | B2 | R906.2 |

256 MB～8 GB 是硬件设计支持的容量范围，未逐型号实测。换颗粒时核对封装、球位、供电、启动兼容性和实际可用扇区。小容量版本需缩减根文件系统、资源和 OTA 回退空间。不要将 8 GB 版分区表直接写入小容量颗粒。

### 上电和屏幕

1. USB6 的 VBUS 进入 U307 形成 SYS_5V。U311 为 U312 提供常供电，U312 读取 CC 状态。USB 数据由 USB0 连接主机。接口仅有 5 V 电压并不能证明可在满载时提供 3 A。
2. `SYS_5V_VALID` 使能五路降压电源，分别对应 IO_3V3、CORE_0V9、DDR_1V35、SYS_1V8 和 CPU_1V1。U308 监控 IO_3V3 并接收 PG_CPU，输出 SYS_RESET_N。详见 [电源、调试与首启](docs/bringup.md)。
3. 面板需要 **每行传输 420 像素，显示第 60～419 列**。桌面按可见区输出，横屏应用再做旋转。GT911 坐标仍为 360 × 960。直接把传输宽度改成 360，会与这份面板配置不一致。
4. 这是 Linux 应用终端。USB 数据连接不自带电脑扩展显示驱动，也未集成 DP Alt Mode。当前电脑监控和媒体联动使用蓝牙。

## 软件与组件

| 目录 | 内容 | 运行条件 |
| --- | --- | --- |
| [板端桌面](software/board/) | LVGL 9.2.2、设置、内存回收、翻页时钟、天气、自选行情与分时折线、性能仪表、声音动效、音乐与歌词、升级和语音界面 | ARM Linux、framebuffer、输入设备。中文界面需本地字体。RGA2 可选 |
| [设备树](software/board/dts/) 和 [驱动](software/board/drivers/) | Linux、U-Boot 板级配置、GT911、DSI、音频、USB、按键与可选扩展 | 对应的 RK3506 SDK、屏厂初始化表、无线驱动和固件。桌面默认直接读取 GPIO |
| [Windows 伴侣与接收器](software/companion/) | 蓝牙 RFCOMM 传递 CPU、内存和选配传感器，支持系统媒体状态、控制和音频频谱 | .NET 8、Windows x64、Linux BlueZ。传感器和媒体数据依赖本机硬件、权限和播放器支持 |
| [本地语音](software/offline-voice/) | 中英文音乐指令、音频分段、关键词识别、意图映射和防重复触发 | ALSA、匹配的 sherpa-onnx 运行库、模型和词表。当前精简 SDK 有运行库版本限制 |
| [应用级 OTA](software/ota/) | Ed25519 签名、摘要与序号检查、心跳确认和版本回退 | 首次部署需建立基线版本并配置自己的密钥。覆盖应用、界面和资源，内核与引导链单独维护 |

天气和行情需自己启用网络辅助程序。天气坐标由本机配置，仓库无默认个人位置。音乐支持本地合法音频及同名 LRC，PC 端使用系统公开媒体接口；仓库不提供歌曲、歌词库或播放器插件。可选云端语音与离线识别相互独立，默认不附带服务凭证。

### 先在本机验证

使用 Python 3.10 或更高版本，从仓库根目录执行。第一项读取网表和装配数据并检查关键网络、主板与开孔位置以及 3MF 内容。第二项从设计数据在临时目录重建 KiCad 工程，比较生成结果。

```sh
python3 tools/check_project.py
python3 hardware/rebuild.py --check
# 另装 KiCad 10 并将 kicad-cli 加入 PATH 后可执行
python3 hardware/rebuild.py --check --verify
```

Linux 或 WSL 下只需 GCC 即可测试三个离线解析器及行情协议。完整桌面自测需外部 LVGL 9.2.2、jsmn、GCC/G++、Make 和 CMake，详见 [板端构建文档](software/board/README.md)。

```sh
PARSERS_ONLY=1 bash software/board/build.sh host
export LVGL_DIR="$PWD/local/lvgl"
export JSMN_INCLUDE="$PWD/local/jsmn"
bash software/board/build.sh host
```

### 编译板端

1. 准备匹配的 Rockchip Linux 6.1、U-Boot、Buildroot、ARM hard-float 交叉编译器及 sysroot。将相关外部文件放入不受版本控制的 `local/`，或修改下方路径。
2. 获取同型号面板的正扫初始化表和 GT911 配置。将两份本地输入分别命名为 `normal.txt`、`gt911.cfg`，再生成设备树包含文件和固件。可额外传入 `--reverse`。工具会检查记录数、指令长度、延时、触摸分辨率和校验和。

```sh
python3 tools/prepare_panel.py --normal local/normal.txt --touch local/gt911.cfg --out local/panel
export PANEL_DIR="$PWD/local/panel"
export KERNEL_DIR="$PWD/local/sdk/kernel"
export UBOOT_DIR="$PWD/local/sdk/u-boot"
MMC_HZ=25000000 bash software/board/check-dts.sh
```

3. 按 [设备树和内核集成步骤](software/board/README.md) 将面板包含目录、GT911 数据、配置片段和目标驱动接入自己的 SDK。Linux DTS 默认上限 50 MHz，可选 25 / 40 MHz；U-Boot 源设备树为 25 MHz。首次上板建议先选 25 MHz。检查脚本只生成验证用 DTB，正式镜像需采用同样的参数。
4. 准备许可范围合适的中文字体，将编译器加入 PATH。下面生成可供 Buildroot 合并的应用目录，目标目录必须尚不存在。

```sh
export CROSS_COMPILE=arm-none-linux-gnueabihf-
export SYSROOT="$PWD/local/sysroot"
export UI_FONT="$PWD/local/fonts/ui.ttf"
export LOCAL_HELPERS=1
bash software/board/build.sh arm
bash software/board/make-overlay.sh "$PWD/local/rootfs-overlay"
```

5. 将 overlay 合入目标根文件系统，核对库、固件、启动脚本和分区大小。再由目标 SDK 生成匹配的镜像。PC 伴侣、语音和 OTA 有独立部署步骤，初次验证可以暂不启用。

## 验证记录与已知限制

| 检查项 | 结果 |
| --- | --- |
| 原生设计 | 与私有原件做了 33 组只读对照，原理图线端、布线及相关几何匹配。原生 GUI 导入与回存仍待验证 |
| KiCad 重建 | 917 个逻辑引脚一致，重建库 ERC 为 0，未发现短路。简化符号使用无源引脚，不能排除电源方向或驱动冲突 |
| PCB 制造前复核 | 6 个开关共 12 处定位孔间距错误，8 处过孔警告，2 处铜箔毛刺警告，U902 有 20 个 NC/RFU 无实体焊盘。高位 eMMC 的 3 处预期未连接单列 |
| 外壳 | 8 个单件模型网格封闭，两盘 9 件另附试块。简化总装的 66 组检查通过，待实物试装、排线和热测试 |
| Linux 与 LVGL | ARM 交叉构建和主机自测通过，页面各打开与关闭 1,100 次。设备树编译保留外部基础树警告。未重打整机镜像 |
| 电脑与 OTA | Windows Release 自测、蓝牙解析器与 OTA 安装器离线测试通过。真实无线联调、掉电恢复仍需复验 |
| 离线语音 | 意图自测通过。ARM 源文件可编译，当前测试环境的运行库无法完成严格链接。需解决 [ABI 版本差异](software/offline-voice/README.md) 并实测拾音 |

## 资料与使用边界

[目录说明、外部依赖与权利说明](docs/sources.md) 记录了公开版的来源和删减。重新生成接线页可运行 `python3 tools/wiring.py`。修改硬件后请同时复核原生工程、数据表、KiCad 和外壳坐标，四者不会自动双向同步。

提交问题时建议给出板型、eMMC 容量和位宽、SDK 版本、可复现步骤及已脱敏的日志。请勿附上网络配置、设备地址、凭据、签名材料、实际录音或个人截图。
