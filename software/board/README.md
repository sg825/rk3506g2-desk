# RK3506G2 板端软件

本目录包含 Linux 下的 LVGL 桌面、按需启动的辅助程序、板级设备树、驱动和 BusyBox 启动脚本。可以先在 Linux 主机做无屏测试。制作可启动镜像还需要外部 SDK、引导链、分区表、目标根文件系统以及与实物配套的显示、触控和无线资料。

## 一、先做离线测试

在本目录打开 Bash。仅验证天气、行情和批量报价解析器时，安装 GCC 即可。测试使用合成输入，不带网络客户端。

```bash
PARSERS_ONLY=1 bash build.sh host
```

完整桌面依赖 Linux、glibc、GCC/G++、Make、CMake、LVGL **9.2.2** 源码和头文件版 jsmn。将外部依赖放到仓库根目录下被忽略的 `local/` 中，或调整环境变量指向自己的目录。脚本全程使用本地文件，不下载依赖。

```bash
export LVGL_DIR="$PWD/../../local/lvgl"
export JSMN_INCLUDE="$PWD/../../local/jsmn"
test -f "$LVGL_DIR/lvgl.h" && test -f "$JSMN_INCLUDE/jsmn.h"
bash build.sh host
```

主机构建会自动执行 `--self-test`，覆盖横竖屏切换、翻页时钟跨日与息屏策略、触控焦点、无线解析、行情、音乐、语音、离线指令及升级页面的资源回收。手工复测时沿用启动脚本的 glibc 参数，以免分配器缓存干扰堆增量测量。

```bash
GLIBC_TUNABLES=glibc.malloc.tcache_count=0 MALLOC_ARENA_MAX=1 \
  ./build/host/hw-orb-desktop --self-test
./build/host/hw-orb-desktop --preview build/host/clock.xrgb 6
```

预览输出为 360 × 960 的原始 32 位像素，横屏页已经按面板方向旋转。路由号 0 为主页，6 为时钟，7 为行情，8 为电脑监控，9 为声音动效，10 为音乐，11 为升级，12 为语音。请勿在主机上无参数启动桌面，无参数模式会访问真实的显示和输入设备。

## 二、配置字体和编译 ARM 程序

默认使用外部 LVGL 的拉丁字符字体，只适合编译和流程测试。**部署中文界面前请提供有使用权的中文字体**。安装 Python 3 和 Pillow 后，设置 `UI_FONT` 指向本机字体文件。可选的 `NUMBER_FONT`、`MONO_FONT` 分别用于大数字和等宽字符。`FULL_CJK=1` 会额外生成基本汉字和 GB2312 符号以显示动态曲名、歌词，编译时间、存储和内存开销均会增加。默认仅收录源文件中使用的字符和 ASCII。

使用匹配目标 glibc 的 ARM 32 位 hard-float 工具链。下例假设交叉编译器在 PATH 中，`SYSROOT` 指向目标库和头文件目录。桌面使用 Cortex-A7 与 NEON/VFPv4，默认走 CPU 刷屏。

```bash
export CROSS_COMPILE=arm-none-linux-gnueabihf-
export SYSROOT="$PWD/../../local/sysroot"
export UI_FONT="$PWD/../../local/fonts/ui.ttf"
export LOCAL_HELPERS=1
bash build.sh arm
bash make-overlay.sh build/arm/rootfs-overlay
```

| 构建变量 | 启用内容 | 额外依赖 |
| --- | --- | --- |
| `LOCAL_HELPERS=1` | Wi-Fi 配置、声音电平 | libcrypto、ALSA |
| `NETWORK_HELPERS=1` | 天气、单项行情、批量报价 | libcurl、目标机 CA 证书和正确时间 |
| `CLOUD_VOICE=1` | 可选的实时语音程序 | libcurl、libcrypto、ALSA、目标机 CA 证书 |
| `RGA=1` | 尝试 RGA2 加速，失败后走 CPU | `RGA_DIR` 指向匹配的 linux-rga 源码，`RGA_LIB` 指向已编译的 ARM 静态库 |
| `JOBS`、`BUILD_DIR` | 构建并行度和输出目录 | 默认并行度 4，主机与 ARM 分别使用 `build/host`、`build/arm` |

可选程序默认关闭。主机上也可启用前三项进行离线自测，需提供对应主机开发库。更换工具链、目标架构或 sysroot 时请用新的构建目录。切勿把生成的字体、库、可执行文件、预览、日志或用户配置提交到公开仓库。

`make-overlay.sh` 检查 ELF 目标架构，按照相同的导出变量将程序和启动脚本复制到**新目录**，不会刷机。将该目录加入自己的 Buildroot overlay 列表。桌面入口为 `/usr/local/bin/hw-orb-desktop`，辅助程序和扫描脚本在 `/usr/local/libexec/`，启动脚本在 `/etc/init.d/`。外部库、固件和内核模块由目标系统单独安装。先检查模块依赖、设备名、启动脚本重名和进程权限，避免与现有的显示管理器或无线服务冲突。

## 三、设备树与内核驱动

默认配置对应单口 RevF，接线可对照 [引脚表](../../hardware/data/pins.csv) 和 [物料表](../../hardware/data/bom.csv)。

| 硬件 | 软件假设 |
| --- | --- |
| eMMC | 4 位总线，VCC 与 VCCQ 均为 3.3 V，不切到 1.8 V。硬件标注容量范围为 256 MB～8 GB，分区与镜像大小须按实际容量适配 |
| 显示 | 2 通道 MIPI DSI，RGB888，链路 420 × 960，可视宽 360，起始列 60。桌面要求 `/dev/fb0` 为 420 × 960 XR24 |
| 输入 | GT911 位于 GPIO 模拟 I²C 地址 0x5d。桌面通过 `/dev/gpiochip1` 直接读取低有效的 GPIO1_A0、A1、A2 |
| 背光与电源灯 | GPIO0_B4 复用为 PWM0 通道 0 驱动背光。LED1 由 IO_3V3 经 R2 供电，软件不可控 |
| 音频 | SAI3 连接 INMP441 麦克风与 MAX98357A 功放，GPIO1_A3 控制功放使能 |
| USB 与无线 | 唯一的外接 USB-C 接 USB0 设备端。USB1 仅接板内无线模块，GPIO1_A5 控制 U952 供电开关，GPIO1_A6 检测外接 VBUS |

从屏幕供应商获取与型号、批次、方向匹配的原始资料，在仓库根目录使用 [面板转换工具](../../tools/prepare_panel.py)。再回到本目录，设置 `KERNEL_DIR` 指向外部 RK3506 Linux 源码。可选的 `UBOOT_DIR` 用于同时核对 U-Boot 源设备树。需要 GCC、dtc 和 fdtget。

```bash
export KERNEL_DIR="$PWD/../../local/sdk/kernel"
export UBOOT_DIR="$PWD/../../local/sdk/u-boot"
export PANEL_DIR="$PWD/../../local/panel"
bash check-dts.sh
MMC_HZ=25000000 bash check-dts.sh
```

- Linux 默认将 eMMC 上限设为 50 MHz，另支持 25 和 40 MHz。U-Boot 源设备树为 25 MHz。初次调试建议使用 25 MHz，确认信号与读写稳定性后再提高。脚本检查 eMMC 总线与供电、USB、RGA、触控、显示及 GPIO 分配，并验证默认关闭 SPI1 且无灯带节点，诊断日志在 `build/dts/`。
- 将 [Linux DTS](dts/rk3506g2-hw-orb-lite50-rga.dts) 和 [面板连线](dts/hd62002c40-v1.dtsi) 接到外部内核树。预处理器需加入 `-I"$PANEL_DIR"`，以找到 `hd62002c40-v1-init-normal.dtsi`。使用较低频率时，正式构建也要传 `-DHW_ORB_MMC_HZ=25000000` 或对应频率。`check-dts.sh` 不会替你修改 SDK。
- [内核配置片段](config/linux.fragment) 以 Rockchip Linux 6.1 为基准。将 `$PANEL_DIR/firmware/hw-orb/goodix/hd62002c40-v1.bin` 放入外部内核树对应相对路径供内建驱动使用。若改用模块加载，请把匹配的配置安装到目标机 `/lib/firmware/goodix/` 并相应调整内核配置。
- [U-Boot DTS](dts/u-boot/rk3506-hw-orb-uboot.dts) 依赖对应 SDK 的 `rk3506.dtsi` 与 `rk3506-luckfox.dtsi`。检查最终 SPL、U-Boot 生成的设备树，确认其对板级设置的覆盖情况。
- [Buildroot 配置片段](config/buildroot.fragment) 只列包和基本策略。请将两个片段分别合并到相应平台的基础配置，确认 Kconfig 实际生效的选项。无线网卡需另外提供匹配的驱动、固件和蓝牙配置。

### 选配硬件与实验驱动

单口 RevF 无需构建本目录的外部模块，直接运行 `bash build-drivers.sh` 会提示未选择模块并退出。选配驱动需要已经配置、编译过且具备匹配 `Module.symvers` 的内核构建目录。驱动程序使用前面设置的 `CROSS_COMPILE`，结果默认在 `build/drivers/`。不同方案请使用独立的输出目录，按需安装对应模块并更新目标机的模块依赖。

**WS2812B 扩展板**。RevF 的 U901 第 12 脚（RM_IO9 / SPI1 MOSI）未布线，没有电平转换器或灯带。以下步骤仅适用于另行布线并带电平转换的硬件。驱动面向 8 颗 WS2812B。

1. 将 [灯带内核选项](config/ws2812.fragment) 合并到内核配置中，重新生成匹配的内核构建目录。
2. 对 Linux 设备树的正式构建额外传入 `-DHW_ORB_WS2812=1`。U-Boot 阶段仍保持 SPI1 关闭。
3. 在本目录执行以下检查和模块编译命令。

```bash
export KERNEL_BUILD="$KERNEL_DIR"
HW_ORB_WS2812=1 BUILD_DIR=build/led-dts bash check-dts.sh
HW_ORB_WS2812=1 BUILD_DIR=build/led-driver bash build-drivers.sh
```

安装 `leds-hw-orb-ws2812.ko` 后，启动脚本仅在运行中的设备树启用 SPI1 且 `rgb@0` 设备兼容标识匹配时才请求加载。默认 RevF 和不匹配的设备树均跳过。

**实验性 Cortex-M0 按键**。在 `check-dts.sh` 和 `build-drivers.sh` 中设置 `HW_ORB_M0=1`，并为驱动脚本设置裸机编译器前缀 `MCU_PREFIX=arm-none-eabi-` 才会启用。这个方案需要对应的 Rockchip 固件接口和预留内存，模块会直接控制时钟、复位和共享内存。固件路径为 `/lib/firmware/hw-orb/m0-keys.bin`。**当前桌面直接占用相同的三个 GPIO，不能同时加载 M0 按键模块。** 若采用该方案，须先把桌面按键输入改到 evdev，并核对目标内存图。

## 四、运行时接入与隐私

- **网络和时间**。板端 Wi-Fi 使用 `wlan0`、wpa_supplicant、wpa_cli、dhcpcd，配置保存在板端 `/etc/hw-orb-wifi/`。蓝牙扫描需要 BlueZ。时钟默认 UTC+8，可设置 `TZ`。按需向 `S43hw-orb-time` 提供 `HWORB_NTP_SERVER`，并在外部 BusyBox 启用带脚本回调的 ntpd。
- **天气与行情**。天气程序要求桌面进程环境同时存在十进制的 `HWORB_WEATHER_LAT` 和 `HWORB_WEATHER_LON`。未配置时不请求天气。启用后翻页时钟会向 Open-Meteo 发送坐标，行情页会向东方财富请求所选代码。自选列表存放在板端 `/etc/hw-orb-stocks.conf`。接口、数据授权和使用条件由各服务方决定，使用前请自行核实。
- **语音**。云端助手只在选配编译和安装后可用。将个人凭据和可用的实时模型名分别保存在设备本地 `/etc/hw-orb-voice/api-key`、`/etc/hw-orb-voice/model`。凭据文件必须由运行账户所有，权限设为 `0600`。提交语音或文字会把输入和会话上下文发送给 OpenAI，可能产生费用。离线音乐控制走 [离线语音模块](../offline-voice/)，接口是 `/run/hw-orb-desktop/intent.sock`。安装可执行的离线语音程序后，桌面会按需自动启动本地拾音进程。
- **电脑与音乐**。按 [蓝牙伴侣文档](../companion/) 部署接收器，使用 `/run/hw-orb-link/` 交换状态和命令。本地播放另需可输出至 ALSA 的 `/usr/bin/ffmpeg`。曲库索引位于 `/var/lib/hw-orb-music/index.json`，曲目和可选的同名 LRC 文件位于其相邻的 `tracks/`。可参考 [本地音乐解析和测试](lvgl-desktop/local-music-app.h) 中的合成样例，只导入获准使用的文件。
- **升级**。默认 overlay 使用普通文件。选择 [OTA](../ota/) 时请遵照其目录、签名和启动恢复约定，将更新入口改为指向当前版本的符号链接。升级包要求同时构建本地辅助程序与数据接口程序。启动脚本没有预置任何密钥，也不会自行建立基线版本。

所有实机配置、录音、命令、媒体、抓包、用户目录和日志都应留在本地。源码中仅保留通用接口和合成测试值，测试网络使用文档地址和虚构无线标识。

## 五、验证范围

本次在 Linux 主机使用本地依赖完成了离线解析测试、100 轮桌面切换、25 轮 OTA 页面测试和 14 项云端语音程序离线测试。桌面测试累计打开、关闭各 1100 次，两处堆增量均为 0。ARM hard-float 桌面、RGA 后端、可选辅助程序、两项内核模块与 M0 固件均已交叉编译。测试用本地字体仅用于验证生成与链接，未检查完整中文字形效果。

使用本地配套面板数据检查了 RevF 的 Linux 三档频率和 U-Boot 源设备树，并单独检查了灯带选配设备树和模块构建。模拟加载检查覆盖了 SPI1 关闭、兼容标识匹配与不匹配的场景。外部基础设备树仍有时钟节点、重复地址、别名和图连接等 dtc 警告，请核对各自 SDK 的日志。未重制整机镜像、烧写开发板或联网测试各项服务。实际启动、显示、触控、无线、音频和升级流程仍需在对应硬件上验证。
