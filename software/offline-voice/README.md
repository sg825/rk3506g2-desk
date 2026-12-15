# 离线音乐语音控制

`offline-voice.c` 在设备本地完成拾音、分段、关键词识别和意图发送。进程只允许上一首、下一首、播放、暂停、增大音量和减小音量六种意图。它不连接云端、不执行语音文本对应的命令，也不写入麦克风录音。

## 准备本地依赖

需要支持 C11 的 Linux ARM hard-float 工具链、目标 ALSA 开发库、兼容的 sherpa-onnx C API 与对应推理运行库。请自行取得有权使用的依赖和模型，并核对架构、动态链接器、C 库和运行库版本。这里不附带第三方源码、头文件、模型、字典、音频样本或二进制。

识别器使用 16 kHz、80 维特征的流式 Transducer 关键词模型。以 `MODEL_DIR` 表示在仓库外准备的模型目录，包含相互匹配的 `encoder.onnx`、`decoder.onnx`、`joiner.onnx` 和 `tokens.txt`。中英文指令生成器要求拼音声韵母与英文音素兼容的词表，并从外部 `EN_LEXICON` 文件读取英文发音。

在本目录运行以下命令。程序生成 20 个中英文短语对应的关键词条，检查每个音素是否存在于词表。若发音缺失、模型不匹配或目标文件已存在，命令会停止。生成结果仅供本地使用。

```bash
python3 generate-keywords.py --tokens "$MODEL_DIR/tokens.txt" \
  --lexicon "$EN_LEXICON" --output "$MODEL_DIR/keywords.txt"
```

## 编译

将 `CROSS_COMPILE` 设为编译器前缀，`SYSROOT` 指向目标根目录。`SHERPA_INCLUDE` 下应有 `sherpa-onnx/c-api/c-api.h`，`SHERPA_LIB` 指向匹配的 ARM 库目录。

```bash
mkdir -p out
"${CROSS_COMPILE}gcc" --sysroot="$SYSROOT" -std=gnu11 -Os -Wall -Wextra \
  -I"$SHERPA_INCLUDE" offline-voice.c -o out/hw-orb-offline-voice \
  -L"$SHERPA_LIB" -Wl,-rpath-link,"$SHERPA_LIB" \
  -lsherpa-onnx-c-api -lasound -lm -pthread
```

交叉构建时，目标根目录还须包含这些共享库依赖的兼容运行库。部署后应由目标系统的动态链接器解析这些依赖。不要将开发机上的库直接复制到 ARM 设备。

**兼容性限制。** 本次核验的 sherpa-onnx 1.12.21 ARM hard-float 动态库及其 ONNX Runtime 依赖需提供 `GLIBC_2.34`、`GLIBCXX_3.4.29` 和 `CXXABI_1.3.13` 等符号。本地精简工具链只提供到 `GLIBC_2.33`、`GLIBCXX_3.4.28` 和 `CXXABI_1.3.12`。该组合能编译源文件，完整链接检查未通过。请使用匹配的目标运行库或针对目标根目录重新构建识别库。其他版本可用 `readelf --version-info` 比较各共享库所需与提供的符号。

## 分步验证

若要在 Linux 主机上单独检查六种意图映射和 1.5 秒去抖，只需 GCC、主机 ALSA 开发头文件和上述外部 C API 头文件。下面的测试模式不加载模型、不访问麦克风、不链接 ARM 共享库，生成的测试程序不能部署为识别服务。

```bash
mkdir -p out
gcc -std=gnu11 -O2 -DHWORB_INTENT_TEST -I"$SHERPA_INCLUDE" \
  offline-voice.c -o out/test-intents
out/test-intents
```

完整程序也可在架构及动态库匹配的环境中执行相同的自测。

```bash
out/hw-orb-offline-voice --self-test
```

再用自己的短 WAV 文件检查模型。`--wav` 只输出识别到的意图和统计信息，不向桌面发命令。输入文件大小限制为 8 MiB。

```bash
out/hw-orb-offline-voice --model-dir "$MODEL_DIR" --wav "$INPUT_WAV"
```

在有权使用麦克风的环境中，可用下列命令测试 10 秒。`--standalone` 跳过音乐页检查，`--dry-run` 阻止发送控制意图。默认 ALSA 输入为 `hw:0,1`，可用 `HWORB_CAPTURE_DEVICE` 覆盖。

```bash
out/hw-orb-offline-voice --model-dir "$MODEL_DIR" --standalone --dry-run --seconds 10
```

## 对接桌面

将程序安装为 `/usr/local/libexec/hw-orb-offline-voice`。桌面无参数启动时从 `/usr/local/share/hw-orb-offline-voice/model` 读取模型与关键词，正常模式会向 `/run/hw-orb-desktop/intent.sock` 发送意图，并通过 `offline-voice-status.json` 发布本地运行状态。该状态包含最近一次识别结果和采集统计，不应对外分发。

当前板级实现假设扬声器和麦克风共用时钟，采集格式为 48 kHz 双声道 S32_LE。程序选取能量较强的通道，低通后抽取到 16 kHz。最初约半秒有效输入用于估算环境噪声。每段最多五秒，队列容量为两段。实际识别率受麦克风增益、环境噪声和播放回声影响，需用自己的硬件与模型验证。
