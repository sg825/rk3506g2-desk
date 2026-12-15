# Windows 蓝牙伴侣与板端接收器

PC 程序在系统托盘显示连接状态，通过经典蓝牙 RFCOMM 向桌面发送数据。默认仅发送 CPU 占用率、内存用量、总内存和协议元数据。设备名称统一显示为 `PC`。程序不会联网查询歌曲、读取播放器私有接口、记录音乐历史或自动配对。

## 编译与自测

在 Windows x64 上使用 .NET 8 SDK。目标系统为 Windows 10 2004 或更高版本。项目文件通过 NuGet 引用 LibreHardwareMonitorLib 和 NAudio.Wasapi。仓库不包含这些库及其驱动，分发自行构建的产物前需核对依赖许可和附带声明。

在本目录运行 PowerShell 命令。

```powershell
dotnet build -c Release
dotnet run -c Release --no-build -- --self-test
$LASTEXITCODE
```

退出码 `0` 表示音频频谱、消息编码和配置格式自测通过。自测不会采集声音、读取传感器或连接蓝牙。

板端使用 Linux、BlueZ、D-Bus 和外部 `jsmn.h`。设置 `CROSS_COMPILE` 为 ARM hard-float 工具链前缀，`SYSROOT` 为目标根目录，`JSMN_INCLUDE` 指向所用头文件目录。在本目录运行以下 Bash 命令。

```bash
mkdir -p out
"${CROSS_COMPILE}gcc" --sysroot="$SYSROOT" -Os -Wall -Wextra \
  -I"$JSMN_INCLUDE" -I"$SYSROOT/usr/include/dbus-1.0" \
  -I"$SYSROOT/usr/lib/dbus-1.0/include" receiver/receiver.c \
  -ldbus-1 -o out/hw-orb-pc-link
```

也可以在 Linux 主机独立验证解析器。需要 GCC、Python 3 和 UBSan 运行库，不需要蓝牙硬件。若头文件目录中有空格，请在 `CPPFLAGS` 内保留引号。

```bash
mkdir -p out
gcc -std=c99 -Wall -Wextra -Werror -I"$JSMN_INCLUDE" \
  receiver/command-parser-test.c -o out/test-parser
out/test-parser
CPPFLAGS="-I\"$JSMN_INCLUDE\"" python3 -B receiver/test-command-parser.py
```

## 初次连接

1. 在 Windows 与 BlueZ 中使用支持双方确认的方式完成经典蓝牙配对，核对两侧显示的确认码并授权该服务。接收器要求经过身份验证的加密连接。它不会开启可发现模式、自动接受配对或接管系统配对代理。
2. 在本机生成一个新的服务 UUID，例如运行 PowerShell 表达式 `[guid]::NewGuid().ToString()`。两端的 `HWORB_SERVICE_UUID` 使用同一个值。该值用于发现服务，不能替代配对。
3. Windows 进程环境变量 `HWORB_BOARD_ADDRESS` 填板卡的经典蓝牙地址。板端 `HWORB_PEER_ADDRESS` 填电脑的经典蓝牙地址。地址均采用六组两位十六进制数，以冒号连接。请将这些值留在本地。不要将配置或配对存储加入仓库。
4. 在运行 BlueZ 和系统 D-Bus 的板端启动 `hw-orb-pc-link`。进程需要注册 BlueZ Profile 的权限，且应与桌面使用同一运行账号。若 BlueZ 重启，请重启接收器以重新注册。
5. Windows 上在设好环境变量的同一终端运行 `dotnet run -c Release --no-build`。托盘菜单支持查看连接状态与退出。断线时程序会自动重试。

## 可选数据与控制

| Windows 环境变量 | 作用 |
| --- | --- |
| `HWORB_EXTENDED_SENSORS=1` | 尝试读取 GPU 负载、温度和风扇转速。硬件或驱动不支持的项目显示为空。 |
| `HWORB_MEDIA=1` | 允许音乐页面读取 Windows 当前媒体会话的标题、作者、状态和进度，并按会话能力执行播放、暂停、切换与定位。 |
| `HWORB_AUDIO=1` | 分析系统混音输出，包含其他应用的声音。只发送电平和 24 个频段的数值，不保存或发送原始音频。 |
| `HWORB_VOLUME_APP` | 可选的本机进程名，省略扩展名。开启 `HWORB_AUDIO` 后才会读取并允许调节相应应用的音频会话音量。留空时不调节，系统主音量保持不变。 |

每次启动前设置开关。媒体与频谱只在收到 `music_open` 后启用，音乐页每两秒续期一次。离开页面或超过 5.5 秒没有续期后停止。媒体控制依赖播放器向系统提供的能力，不能保证每个应用都支持进度定位。此版本不提供歌词检索。

## 接口

PC 以换行分隔 UTF-8 JSON，每帧最多 16,000 字节。板端写入 `/run/hw-orb-link/state.json`，桌面通过同目录的 `command.json` 发送命令。该目录权限为 `0700`，正常断开时清理这两份运行状态。开启媒体共享后，临时状态中可能出现播放信息，请勿上传运行目录。

命令最多 512 字节，使用板端单调时钟毫秒值作为递增 `id`。接收器校验字段、取值范围和五秒有效期。允许的动作有 `music_open`、`music_close`、`previous`、`next`、`play_pause`、`volume` 和 `seek`。PC 定位还要求 `track_id` 与当前曲目一致。该标识在切换曲目时随机生成。
