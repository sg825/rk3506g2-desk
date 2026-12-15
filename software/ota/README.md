# 应用级 OTA

此模块管理 RK3506G2 上的桌面应用及配套程序。安装器验证 Ed25519 签名、硬件与 ABI 标记、递增序号和各文件的 SHA-256 摘要。它通过切换版本目录并观察桌面心跳来确认升级。内核、引导程序、根文件系统镜像和设备配置均不在包内。

**无线入口使用明文 HTTP。只在可信且隔离的本地网络内临时开启，禁止映射到公网。** 配对码无法加密传输。私钥只留在签名主机，升级设备只配置公钥。仓库不提供密钥、证书、可执行程序、固件或升级包。

## 在 Linux 主机验证

安装 GCC、OpenSSL 开发包、Python 3.10 或更高版本，以及支持 Ed25519 的 Python `cryptography`。在本目录执行以下命令。

```bash
python3 -B test-installer.py
```

这组测试在临时目录建立独立的 `OTA_TEST` 可执行文件、模拟桌面、一次性密钥和签名数据，覆盖格式校验、版本切换、重放拒绝、启动失败、回退、中断恢复、空间不足、互斥和初始版本生成。不要在测试时使用 Python 的 `-O` 选项。测试不启动 HTTP 服务，也不访问板卡。不能将定义了 `OTA_TEST` 的程序部署到设备。

## 构建板端程序

在 Bash 中将 `CROSS_COMPILE` 设为 ARM hard-float 编译器前缀，`SYSROOT` 指向含 OpenSSL 开发库的目标根目录。编译器、系统头文件和依赖库需自行提供。

```bash
mkdir -p out
"${CROSS_COMPILE}gcc" --sysroot="$SYSROOT" -Os -Wall -Wextra \
  ota-install.c -lcrypto -o out/hw-orb-ota
"${CROSS_COMPILE}gcc" --sysroot="$SYSROOT" -Os -Wall -Wextra \
  ota-http.c -o out/hw-orb-ota-http
```

## 准备并签名

1. 在仓库外创建专用的受限目录存放自己的 Ed25519 私钥。`package.py` 读取无口令 PEM，须通过文件权限和受控签名环境保护。`SIGNING_KEY` 环境变量填写文件路径。打包器会在该目录保留 `sequence.txt` 和锁文件。请随私钥备份计数器，并保持同一信任域内的序号单调递增。
2. 设置 `APP_TREE` 为独立的应用暂存目录，仅放有权部署的文件。主程序和五个编译型辅助程序来自 [板端工程](../board/build.sh) 的 ARM 构建，启用 `LOCAL_HELPERS=1` 和 `NETWORK_HELPERS=1`。将 [radio-scan.sh](../board/lvgl-desktop/radio-scan.sh) 放到下表对应位置。
3. 设置 `DIST` 为仓库外的独立输出目录。每个升级包必须使用新文件名。打包器在签名前预留序号，失败可能消耗一个序号，允许跳号。

| 输入位置 | 用途 |
| --- | --- |
| `bin/hw-orb-desktop` | 必需的 ARM 桌面程序 |
| `libexec/hw-orb-audio-meter`、`libexec/hw-orb-radio-scan`、`libexec/hw-orb-wifi-connect` | 必需的本地辅助程序 |
| `libexec/hw-orb-stock-fetch`、`libexec/hw-orb-quotes-fetch`、`libexec/hw-orb-weather-fetch` | 必需的数据接口程序 |
| `libexec/hw-orb-voice` | 可选的语音程序 |
| `share/` | 可选只读资源，不能包含私钥、配置、日志或个人资料 |

**首次部署**时在支持 Unix 文件权限和符号链接的 Linux 文件系统上运行下列命令。`--initial-tree` 生成全新的离线暂存目录，仅供制作初始系统使用。它不会操作设备。

```bash
python3 package.py --key "$SIGNING_KEY" --input-tree "$APP_TREE" \
  --version 1.0 --output "$DIST/first.hwota" --initial-tree "$DIST/baseline"
```

后续升级只生成签名包和本地清单。每包最多 128 个文件，清单上限 16 KiB，总大小上限 64 MiB。打包器不接受符号链接和未列出的可执行程序。

```bash
python3 package.py --key "$SIGNING_KEY" --input-tree "$APP_TREE" \
  --version 1.1 --output "$DIST/update.hwota"
```

## 集成到系统镜像

- 将 `hw-orb-ota` 和 `hw-orb-ota-http` 安装到 `/usr/local/sbin/`，将 `index.html` 放在 `/usr/share/hw-orb-ota/`，将与签名密钥匹配的公钥预置到 `/etc/hw-orb-ota/public.pem`。这些文件只应由受信任的系统管理者写入。
- 首装时将 `baseline` 整个目录置于可持久化的 `/var/lib/hw-orb-ota`，保留文件权限与符号链接。将 `/usr/local/bin/hw-orb-desktop` 和相应的 `/usr/local/libexec/hw-orb-*` 入口分别链接到该目录 `current/bin/` 和 `current/libexec/` 下的对应程序。不要使用初始目录覆盖有历史版本的设备。
- 安装 [桌面启动脚本](../board/init/S99display) 至 `/etc/init.d/S99display`。启动桌面之前先执行 `hw-orb-ota recover` 并检查退出码。若失败，请停止自动启动并排查持久化目录和公钥。桌面需要在 `/run/hw-orb-desktop/` 更新 `desktop.pid` 和含 `pid`、`heartbeat_ms`、`frames` 的 `state.json`。
- 设备设置页按需调用 `hw-orb-ota-http --open` 或 `--close`。服务仅绑定 `wlan0` 的 IPv4 地址与端口 `8787`，开放十分钟。请使用设备屏幕显示的地址和临时配对码。五次错误输入会关闭窗口。
- 如果新进程未通过启动检查，安装器尝试恢复上个版本。`rollback` 用于切回已验证的上一版本，`repair` 用于运行时处理未完成事务。回退不会降低最高已用序号。安装器保留旧版本目录，需要在设备维护计划中另行管理剩余空间。

主机测试仅验证模拟进程与文件系统行为。实际屏幕、无线网络、开机顺序、断电恢复和运行库兼容性仍需在自己的测试设备上验证。
