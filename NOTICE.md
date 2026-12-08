# 第三方组件与许可说明

根目录的 [MPL-2.0 许可证](LICENSE) 适用于本仓原创代码，版权为 BoBoOS contributors。下列上游代码、字体、数据和库保留各自的版权与许可。**本次预览提供源码，不提供刷机包；本仓的 MPL-2.0 许可不是整机镜像的分发许可。** 下文分别列出随仓库提供的内容和构建时另取的输入。

## 随仓库分发的代码和数据

| 组件与位置 | 来源、改动及应保留的声明 |
| --- | --- |
| [面板驱动和 WLAN 适配](third_party/sifli-epd-platform/) | 来自 [SiFli-EPD-Platform](https://github.com/OpenSiFli/SiFli-EPD-Platform) `74d2dafe859489de1b9962bb636a4079c42a0b2e`，SiFli Technologies (Nanjing) Co., Ltd.，[Apache-2.0](third_party/sifli-epd-platform/LICENSE)。还包括 [原布局工程](project/) 和 [A/B 工程](project-ab/) 中的平台分区、链接与面板配置。BoBo 改过面板刷新、波形读取、WLAN 日志和射频适配，增加了平台服务替身、跟踪及 TF 卡保护代码。[目录说明](third_party/sifli-epd-platform/NOTICE.md) 可查上游路径，但不是现行改动的完整清单；后续改动见文件内 `bobo-sifli` 标记。分发时保留原声明、许可全文及本地修改说明。 |
| [二级引导程序](bootloader/) | 基于 SiFli-SDK `f0cb4ac0dfaf07a19b1a632717b80b60f4f22885` 的 `example/boot_loader/project/sf32lb57x/`。保留文件中的 SiFli、Arm 等版权和 Apache-2.0 声明。BoBo 在 `board/main.c` 和 `board/SConscript` 接入 A/B 启动，新增选槽、回退和写保护代码；这些不是未改动的 SDK 文件。 |
| [WebServer](third_party/arduino-esp32-webserver/) | arduino-esp32 4.0.0（pioarduino 61.04.00-RC1）的 `libraries/WebServer/src`，Ivan Grokhotkov 等。库文件头声明 LGPL-2.1-or-later；SiFli 兼容声明在 [shim/gaps](shim/gaps/)。WebServer 目录没有单独的许可证文件；本仓附有 [LGPL 2.1 全文](third_party/arduinoWebSockets/LICENSE)。静态链接的发行要求见文末。 |
| [libb64](third_party/arduino-esp32-libb64/libb64/) | 来自同一 arduino-esp32 软件包的 `cores/esp32/libb64`；保留 Chris Venter 等的 [作者记录](third_party/arduino-esp32-libb64/libb64/AUTHORS) 和[公有领域声明](third_party/arduino-esp32-libb64/libb64/LICENSE)。 |
| [arduinoWebSockets](third_party/arduinoWebSockets/) | [Links2004/arduinoWebSockets](https://github.com/Links2004/arduinoWebSockets) 2.7.3 服务端源码，Markus Sattler，LGPL-2.1-or-later。随库带入的 [libb64](third_party/arduinoWebSockets/libb64/LICENSE) 有自己的公有领域声明；[libsha1](third_party/arduinoWebSockets/libsha1/libsha1.c) 的文件头注明 Steve Reid、«100% Public Domain»，没有单独的许可文件。不要用外层 LGPL 覆盖这些声明。 |
| [http_parser](third_party/http_parser/) | ESP-IDF `components/http_parser`，版本 [2.7.0](third_party/http_parser/sbom.yml)。源自 NGINX（Igor Sysoev），含 Joyent, Inc. 和其他 Node 贡献者的改动。保留 [MIT 条款和版权](third_party/http_parser/LICENSE.txt)。当前 [构建清单](app/SConscript) 也编译 `http_parser.c`，不只是引用头文件。 |
| [JPEGDEC](third_party/JPEGDEC/) | [bitbank2/JPEGDEC](https://github.com/bitbank2/JPEGDEC) `86282979224c8a32fd51e091ed5a35b0c699a52b`，Copyright 2020 BitBank Software, Inc.，[Apache-2.0](third_party/JPEGDEC/LICENSE)。SiFli 编译 `src/JPEGDEC.cpp`，其中包含的 [jpeg.inl](third_party/JPEGDEC/src/jpeg.inl) 已在文件头注明相对上游的改动并指向补丁目录。[三份补丁](third_party/JPEGDEC/bobo_patches/) 记录的是两处 MCU_SKIP 输出处理，以及渐进式 JPEG 缺少色度扫描时的处理。它们是已应用改动的记录，不是构建前要再次应用的补丁。保留版权、许可及修改声明。 |
| [TLS 根证书包](third_party/esp-crt-bundle/) | ESP-IDF 收录的 Mozilla 根证书数据（MPL-2.0），以 ESP-IDF 工具（Apache-2.0）打包后嵌入。输入、生成方法及摘要见[证书包来源说明](third_party/esp-crt-bundle/NOTICE.md)；[SiFli 校验实现](app/net/tls_sifli.cpp) 参照 ESP-IDF 的校验回调。分发时应区分数据与工具，并按 MPL 为对应数据提供来源及获取方式。 |
| [Lua 宿主移植](ported/apps/lua/) | `LuaHostSession` 与 `Gray4LuaCanvas` 源自 `bobo-firmware` 提交 `19729489`，文件头标出上游路径和本地改动。继承自 [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader) 的代码应保留上游 MIT 许可和 `Copyright (c) 2025 CrossPoint Reader organization`，不能只附本仓的版权行。 |

[SF-GAPS 来源清单](third_party/SF-GAPS-SOURCES.txt) 记录了网络库导入时的路径与逐文件 SHA-256；它不包括后来补入的 `http_parser.c`，也不是整个 `third_party/` 的完整性或许可清单。

## 字体和演示资产

| 资产 | 实际输入与分发要求 |
| --- | --- |
| Montserrat Medium（测试图） | [字体目录](third_party/fonts/Montserrat/)，源自 [Montserrat](https://github.com/JulietaUla/Montserrat)，Copyright 2011 The Montserrat Project Authors。嵌入或随软件分发时保留版权和 [SIL OFL 1.1 全文](third_party/fonts/Montserrat/OFL.txt)。 |
| BoBo Serif SC（系统与控制台） | 系统字体取自锁定的 `bobo-firmware` 的 `assets/fonts/`；控制台使用[本仓固定的字体](resources/demo/font/)，这份 TTF 与固件提交 `19729489` 的同名文件一致。两者虽同名，并非可互换的输入。它们是 Adobe 思源宋体 [Source Han Serif SC 2.003R](https://github.com/adobe-fonts/source-han-serif) 的改名、子集化和轮廓转换版本。[来源与修改说明](resources/demo/font/UPSTREAM.txt) 和 [OFL 1.1 全文](resources/demo/font/OFL.txt) 随控制台字体提供，系统字体也有对应文件。分发字体或含字体的镜像时，保留 Adobe 版权、许可及保留名称 `Source` 的声明；衍生字体继续用 OFL，不擅用保留名称，不单卖字体。 |
| Ink v1 演示 | [ink-v1](resources/demo/ink-v1/) 中的应用清单、Lua 和 PNG 来自 `bobo-firmware` 提交 `f6e42ced` 的 `app-sdk/apps/`。保留[随附 MIT 许可证](resources/demo/ink-v1/LICENSE) 中的 CrossPoint Reader 版权。生成的图标和安装包不能代替这些源码与声明。 |
| 其他测试输入 | `lua-2048` 和原生 `devtest` 来自锁定固件的 `app-sdk`；两个加载器反例从[本仓 C 源文件](resources/demo/loader-tests/)编译。[资源生成脚本](tools/demo_assets.py) 由这些输入和 Ink v1 重建控制台资源与 BAPP 安装包，按 [v1983 摘要清单](resources/demo/v1983.sha256) 比对。摘要证明的是内容一致，不授予再分发权。 |

## 构建时另取、可能进入镜像的内容

[构建入口](tools/build-unified.ps1) 按 [README](README.md) 使用干净板仓的 `HEAD`、锁定的 Git 对象和外部库。下列路径若不在本仓，指的是相应依赖仓库中的位置。

- **共享固件与 FreeInk SDK。** [app/fwsrc.lock](app/fwsrc.lock) 固定 `bobo-firmware` 提交及其 `freeink-sdk` gitlink；[导出脚本](tools/fwsrc_lock.py) 从两个提交导出所需目录。共享固件根许可是 CrossPoint Reader 的 MIT，FreeInk SDK 根许可是 `Copyright (c) 2026 FreeInk` 的 MIT；各自携带的第三方内容仍按各自条款。构建导出目录不是一份完整的许可材料包，发行时要从锁定检出保留原文。
- **共享代码使用的库。** 选入范围见[应用源码清单](app/sources.txt)、[应用构建规则](app/SConscript)及 [FreeType 构建规则](ui/SConscript)。例如，BoboLua 使用 Lua 5.5.1（MIT，Lua.org / PUC-Rio）；libopus 1.5.2 的 BSD 三条款见固件 `lib/opus/COPYING`；QRCode 的 MIT 见 `lib/QRCode/LICENSE.txt`。uzlib 的 `tinflate.c` 文件头含 zlib 风格条款，MiniBidi 文件头注明 Ahmad Khalifa、Thomas Wolff 和 MIT；还要核对实际使用的数据表和各文件声明。
- **FreeInk SDK 的嵌入库及数据。** FreeType 提供 FreeType License 或 GPL-2.0-or-later 两种选择；若选 FTL，保留授权并在产品文档致谢，见 `libs/font/FreeInkFont/third_party/freetype/{LICENSE.TXT,FTL.TXT}`。`libs/book/FreeInkBook/third_party/` 下的 expat、miniz、pngle、libunibreak 和英文断词数据各带许可；断词规则要求保留 Gerard D.C. Kuiken 的版权及分发声明。固件中另有同名库、字体与生成的数据，不要把一份上游许可套给所有副本。
- **构建时提供的两个源码库。** [ArduinoJson](https://github.com/bblanchon/ArduinoJson) 7.4.2（MIT）与 [PNGdec](https://github.com/bitbank2/PNGdec) 1.1.6（Apache-2.0，内含另按 zlib 条款分发的 inflate 源码）由调用方提供，并非随本仓分发，也不是从固件提交导出。[公开构建脚本](tools/public_build.py) 校验版本和源码摘要，打包时仍需从对应版本取得版权和许可文本。
- **厂商平台与 SiFli-SDK。** 平台及其 SDK 子模块的固定提交见上表和 [README](README.md)。外部输入包括 RT-Thread、lwIP、mbedTLS、CherryUSB、音频与存储驱动、ADC 按键、stb_truetype、电池曲线等。还包括 AIC8800D40-N 的厂商 Wi-Fi 库/固件、波形读取库 `libepd_waveform_bin_reader_gcc.a` 与平台 `src/boards/epd_e0470a03_57x/waveform/epd_waveform.bin`（嵌入每个应用槽镜像）。平台和 SDK 根目录的 Apache-2.0 不能用来推定每个预编译库、固件和面板数据都可单独或随整机分发。
- **工具链运行库。** 镜像可能链接 newlib 的 libc/libm、libgcc、libstdc++。以实际链接的对象、对应工具链的声明和例外条款为准；GCC 运行库例外并不替其他库授予许可。

## 分发二进制前仍需核对

1. **LGPL 静态链接。** WebServer 与 arduinoWebSockets 静态链接进固件。应随发行物附库的使用声明、版权及 LGPL 全文；按实际采用的 LGPL 条款落实接收者修改库并重新链接该应用的途径。例如按 LGPL 2.1 §6(a) 准备所用库及修改的对应源码、供重新链接的应用目标文件或相应源码、必要的构建和链接材料，并验证接收者能使用它们。发行条件还须允许为自用而修改及为调试这些修改而进行逆向工程。**只有公开仓库、构建命令或镜像摘要，不能据此认定已满足义务。**
2. **厂商二进制与数据。** 针对拟发布的具体版本，核实 Wi-Fi 固件和驱动库、波形及其读取库的再分发条款、适用设备和所需声明。不能确认的组件不得随包分发；若它是镜像必需输入，在解决前不要分发该镜像。
3. **按发行物交付声明。** 以实际链接结果、嵌入资源和生成的测试应用为准，汇集对应的 MIT/BSD/Apache 声明、OFL 文本、证书数据来源、工具链运行库条款及其他所需材料。区分板仓原创、CrossPoint Reader、FreeInk 和各上游的版权。完成源码预检、编译或上板测试均不替代这一步。
