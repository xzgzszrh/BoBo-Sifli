# BoBoOS · 墨云芯（思澈 SF32LB57）

这是 BoBoOS 墨水屏固件的**思澈板级仓库**。目标板 `sf32lb57-epd-gyd7n6` 使用 E0470A03 4.7 英寸面板（684 × 1216）。如果你用的是 Metalio E-Ink 4 或 Plus，请从配套仓 `bobo-firmware` 开始；即使屏幕尺寸相同，也不能互刷。

**这是源码开发者预览，不是刷机包。** 锁定的共享应用已集成 Metalio Plus 2.5.7 b215 与思澈统一代码；b215 是 Plus 的出货版本，不是思澈 OTA 版本。思澈使用自己的镜像号和板级电源实现。 本页的命令只准备输入和构建，不访问串口、不写设备。历史统一版 v1983 有编译记录，不能代替本次预览的完整编译、上板验证或二进制分发许可。

## 代码该改在哪个仓库？

| 仓库 | 负责什么 |
| --- | --- |
| `bobo-firmware` | 阅读器、书库、界面、后台任务和应用 SDK。在 `src/app/SharedApp.*` 改两种芯片共用的行为；乐鑫从 Arduino `setup()/loop()` 调用它们。 |
| `bobo-sifli`（本仓） | RT-Thread 启动、按键、显示、存储、电源、网络、A/B 引导，以及连接共享应用的 [`app/bobo_app_sifli.cpp`](app/bobo_app_sifli.cpp)。源码清单见 [`app/sources.txt`](app/sources.txt)。 |
| `freeink-sdk` | `bobo-firmware` 通过 gitlink 固定的配套 SDK；它不是厂商的 SiFli SDK。 |

[`app/fwsrc.lock`](app/fwsrc.lock) 同时固定共享固件和 FreeInk SDK。构建从 Git 对象导出这两个版本，不使用旧快照或补丁目录。改了共享代码，先在 `bobo-firmware` 提交，再由维护者用 `tools/build-unified.ps1 -Bump <提交> -FirmwareRepo <固件检出目录>` 更新本仓锁文件。只构建已有版本不需要 `-Bump`。

## 依赖

准备 Windows、PowerShell 和 Git。以下示例假设当前目录为 `bobo-sifli`，其上级已有同一套源代码中的 `bobo-firmware`。第一次获取工具和依赖需要网络；安装源和版本不能随意替换。

1. **BoBo 固件与配套 SDK**：先在 `bobo-firmware` 运行 `git submodule update --init --recursive`。子模块取自它所在命名空间下的 `../freeink-sdk.git`。不要用源码 ZIP 或 SDK 最新分支代替锁定提交。
2. **厂商平台和 SDK**：按下列命令获取 [SiFli-EPD-Platform](https://github.com/OpenSiFli/SiFli-EPD-Platform)，平台提交 `74d2dafe859489de1b9962bb636a4079c42a0b2e` 固定 `SiFli-SDK` 在 `f0cb4ac0dfaf07a19b1a632717b80b60f4f22885`。其递归子模块、Wi-Fi 库和面板波形需要在本机可用。
3. **厂商 GCC 环境**：按[厂商安装文档](https://docs.sifli.com/projects/epd-platform/)在该 SDK 检出中安装 GCC 工具链；本入口检查 SDK Python 3.13、SCons 4.10.1、arm-none-eabi-gcc 14.2.1。若自定义 `SIFLI_SDK_TOOLS_PATH`，安装和激活时须一致。不要拿系统 Python 或 PlatformIO 替代这个编译环境。
4. **两个源码库**：[ArduinoJson 7.4.2](https://github.com/bblanchon/ArduinoJson) 与 [PNGdec 1.1.6](https://github.com/bitbank2/PNGdec)。准备各自完整的版本目录（内有 `src/` 和库版本文件），入口会校验实际源码摘要。另准备带 **Pillow 12.2.0** 的 Python，用于重建演示图标；可装在单独的虚拟环境并用 `BOBO_ICON_PYTHON` 指向它，不必修改 SDK 的 Python 包。

```powershell
# 在 bobo-sifli 根目录，一次性准备厂商平台（若已有同一固定版本可复用）。
git clone --no-checkout https://github.com/OpenSiFli/SiFli-EPD-Platform ../SiFli-EPD-Platform
git -C ../SiFli-EPD-Platform checkout --detach 74d2dafe859489de1b9962bb636a4079c42a0b2e
git -C ../SiFli-EPD-Platform submodule update --init --recursive
```

## 构建

下面路径是示例，把 `ArduinoJson-7.4.2`、`PNGdec-1.1.6` 和图标 Python 改为自己的位置。工作目录要**短、不含空格或逗号、尚不存在**，并且位于源码、厂商平台和工具链之外。构建使用本仓已提交的 `HEAD`，请从干净检出运行。

```powershell
$env:SIFLI_PLATFORM = (Resolve-Path ../SiFli-EPD-Platform).Path
. ./tools/sifli-env.ps1 -Platform $env:SIFLI_PLATFORM
$env:BOBO_FIRMWARE_REPO = (Resolve-Path ../bobo-firmware).Path
$env:BOBO_ARDUINOJSON = (Resolve-Path ../ArduinoJson-7.4.2).Path
$env:BOBO_PNGDEC = (Resolve-Path ../PNGdec-1.1.6).Path
$env:BOBO_ICON_PYTHON = (Resolve-Path ../icon-env/Scripts/python.exe).Path

# 检查源码、库、工具链和资源；会重建测试轻应用，但不会编译整机镜像。
./tools/build-unified.ps1 -Check -WorkDir ../bobo-check-01
# 完整 A/B 构建：1983 仅作本地对照号，不代表可对设备升级。
./tools/build-unified.ps1 -Version 1983 -WorkDir ../bobo-build-01 -Jobs 2
```

**产品云配置**：`-Check` 和 `-Version` 使用同一入口。不传文件即禁用产品云服务；不查找当前目录或固件仓的 `.env`，也不读取进程中的 `BOBO_*` 云配置值。要显式启用，可在上述命令追加 `-EnvFile '本机私有配置文件路径'`（Python 入口为 `--env-file FILE`）；指定文件必须存在，内容与校验规则以锁定固件的 `scripts/gen_cloud_config.py` 为准。

生成器来自固件 **Git 导出**，不从工作树补文件；需要先有包含共享生成器及 `BoBoVersion.h` 新接口的固件锁。旧锁缺文件时应停止，不能回退到旧版线上地址。生成的 `generated/cloud/BoboCloudConfig.h` 位于新工作目录，板仓与固件导出树内都不放私有配置文件。板端不再提供单独的开发云地址或 HTTP 降级。未配置时 `bobo_net tls` 默认目标、`get` 和 `dl/range cat` 不发起连接；显式指定非云目标的网络诊断不受影响。

预检生成 `inputs.json`，云配置只记录 `cloud_config_mode`（`disabled` 或 `env-file`），不记路径、端点值或配置摘要。配置过的生成头和镜像会含有编译进去的端点；工作目录应保密，请勿上传或提交。其余字段包含板仓、固件、SDK、库和资源摘要。资源逐项核对 [`resources/demo/v1983.sha256`](resources/demo/v1983.sha256)，缺资源不会跳过。完整构建另生成 `scons-*.log`；只有通过链接、槽大小、波形和嵌入资源检查后，才会写出 `out/app-vN.bin`、分区表、引导程序及 `SHA256SUMS`。**只有 `inputs.json` 而没有这些产物，不算编译通过。**

如果报 SDK 提交不匹配，应检查子模块和当前激活的环境；若报库或资源摘要不匹配，应检查版本与输入文件，不要关闭校验。历史统一版有 17 个尚未移植的弱桩；本入口用 [`app/allowed-stubs.txt`](app/allowed-stubs.txt) 拒绝新增的未知桩。编出镜像也不表示蓝牙、全部轻应用或所有联网功能已在本板验证。

## 真机与恢复边界

这块板使用独立的 A/B 布局。首次安装会替换厂商分区表和引导程序；空的备用槽不能恢复厂商系统。预览版不提供一键烧录。只有在确认板型与面板、备好可读回校验的整片原厂备份、了解恢复路径并取得设备使用权后，才应另行做上板验证。不要直接照用历史工具里的串口号或地址。编译报告与真机报告分开记录，不要附真实会话、Wi-Fi 信息或整片备份。

## 贡献、许可与致谢

[贡献指南](CONTRIBUTING.md) · [安全报告](SECURITY.md) · [本仓许可证](LICENSE) · [第三方组件和分发条件](NOTICE.md)。感谢思澈、RT-Thread、FreeInk SDK 及各组件贡献者。共享阅读器源自 [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader)，相应版权和许可声明予以保留。厂商 Wi-Fi 固件、面板波形和静态链接的第三方库应按实际发行物核对，不能把整机镜像按本仓 MPL-2.0 许可一概分发。
