# LinkHub

面向 ESP32-C3 和蜂窝模组的局域网通信控制台：接收和管理短信、配置通知通道、切换网络，并让 Agent 通过受控的 HTTP API 接入。

**源码预览**：供可信、隔离的局域网环境评估。目前不公开分发预编译固件或开箱镜像；浏览器初装仅在审核后的固件发布时开放。公开的项目介绍页与设备管理控制台是独立的，不要将后者暴露到公网。

| 设备概览 | 短信中心 |
| --- | --- |
| ![LinkHub 设备概览（合成演示数据）](docs/images/overview.png) | ![LinkHub 短信中心（合成演示数据）](docs/images/sms.png) |

截图使用合成数据，号码已掩码，不包含真实设备地址、短信或账号。

## 快速开始

1. 先确认硬件和分区布局。空白板需按下文初始化；已安装且分区匹配的设备可用日常 USB 更新。不要把上游整片镜像直接刷到保留数据的设备。
2. 未配置网络时，在**隔离环境**连接开放的 LinkHub-AP（热点本身无 Wi-Fi 密码），打开默认配网地址 http://192.168.4.1/ 。使用固件配置中的初始管理员凭据（参见 [配置定义](src/config/config.h)），登录后立即改成独立强密码；**不要让设备以共享默认凭据接入日常网络**。
3. 在 Wi-Fi 页保存 2.4 GHz 网络。只保存不会切换；设备正在用其他网络时不提供无中断试连。明确选择切换后，再从路由器客户端列表或串口读取新地址。
4. 在推送页选择通道、填写凭据并保存。从该已保存的通道发送测试样例；「接口已受理」不等于手机已收到。不会通过 SIM 发送测试短信，也不会自动补发；短信备份通道不参与测试。
5. 在 Agents 页复制 HTTP 接入提示词，交给能访问设备地址的 Agent。按需要授予 API Key 的 scope，把 Key 存入 Agent 密钥配置，不要贴进提示词。设备仅公开无秘密的 [SKILL.md](skills/esp32-sms-forwarder/SKILL.md)，无需安装 Python 脚本。

当前管理页面和 Agent API 使用 **HTTP 明文**。不要映射端口到公网，也不要在陌生网络使用开放热点。官方 Bark 地址使用内置根证书验证 TLS；部分继承的连接器未校验证书或允许明文 HTTP，**不要将其用于传输敏感短信或凭据**。短信、日志、配置备份和崩溃转储可能含真实内容、密码或令牌，只保存在设备或受控本机，不要上传或分享。

## 相比上游的修改

- 独立的概览、短信、推送、移动网络、Wi-Fi、Agents、系统设置和诊断页面，支持桌面与手机。短信页显示本地接收、短信中心或发送时间，区分时间来源，时间不可用时不猜测。
- 官方 Bark 按通道保存各自的 Device Key，分组和 TTL 为可选项；支持保存后限流、异步测试，不读取短信正文。广播和故障转移只用于正常转发。
- Wi-Fi 的保存、验证和切换分开；移动运营商的扫描与应用在后台执行，分别报告命令已接受、已注册、失败或尚未确认，不以重启作为正常流程。
- 管理网页改为表单登录；Agent 使用独立的 Bearer Key，短信与配置权限分别授予。配置 API 不用于更改管理员账号或导出全部凭据。
- ESP32-C3 改为单应用分区，网页镜像与短信／日志独立。日常 USB 更新只写指定分区；设备控制台不支持 OTA 及在线上传固件或 Web 镜像；已有板仍走受保护的 USB 更新。

## 硬件与测试

| 项目 | 说明 |
| --- | --- |
| 实测目标 | ESP32-C3 SuperMini 兼容构建配置，4 MiB Flash、原生 USB Serial/JTAG；实测板为 ESP32-C3 与 ML307C 一体板 |
| 蜂窝模组 | 中移物联网 ML307C-DC-EM（实测 AT 固件标识 ML307C-DC-EM-MBRH0S00）；SIM 和 LTE 覆盖需自行确认 |
| 板载连接 | GPIO3 TX → 模组 RX，GPIO4 RX ← 模组 TX，GPIO5 控制模组使能；一体板以自己的原理图、供电与电平为准 |
| 真机已确认 | USB 写入并校验、单应用布局迁移、网页与短信存储挂载、局域网健康接口、网页登录页、公开 Skill、旧 Bark 配置迁移；曾验证入站短信和官方 Bark 转发的基本链路 |
| 离线已确认 | 固件和 Web 镜像构建、浏览器桌面及移动宽度、短信时间与分页、运营商和推送异步状态、授权范围及合成数据的分区迁移／回滚 |
| 尚未承诺 | 不保证各运营商、SIM 或漫游组合的短信投递；注册 LTE 不表示短信正常。已有出站短信网络超时案例。所测 ML307C-DC-EM 数据固件没有可用来电上报，不适合依赖来电提醒。首次刷空白板、其他硬件和所有推送服务未经逐一实测 |

## 本地构建与离线测试

安装 [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html)，在仓库根目录运行：

    pio run -e makergo_esp32c3_supermini
    pio run -e makergo_esp32c3_supermini -t buildfs
    python3 tests/flash_layout_test.py -v
    python3 tests/agent_config_test.py -v
    node --test tests/ota-console.test.cjs

构建会在临时目录压缩 Web 资源，生成独立 Web LittleFS。运行浏览器冒烟测试需 Node.js、Playwright 和 headless Chromium；使用合成接口，不需要登录真机。示例：

    npm install --no-save playwright
    npx playwright install chromium
    node tests/sms-layout-time.smoke.cjs

发布截图不是测试凭据。不要把真实配置导出、日志、短信、固件转储或本地构建目录提交到仓库。

## 安装站预览

安装站目前只用于本机评审，未发布公网网址或预编译 Release。准备由评审批准的静态产物后，按 [安装站预览与托管](docs/HOSTING.md)在本机启动。获批后首选干净公开仓库的 GitHub Pages，备选 free `pages.dev` 的 Cloudflare Pages Direct Upload；不绑自定义域，也不会自动发布。脱离设备控制台的浏览器 USB 安装只供匹配的空白板初始化，**不是**已有设备的升级方法。

## USB 更新与分区

| 分区 | 偏移 | 大小 | 内容 |
| --- | --- | --- | --- |
| NVS | 0x9000 | 20 KiB | Wi-Fi、管理员、通知配置及其他持久设置 |
| factory | 0x10000 | 2880 KiB | 应用固件 |
| userdata | 0x2E0000 | 832 KiB | 短信、日志 |
| web | 0x3B0000 | 256 KiB | Web 资源与 SKILL.md |
| coredump | 0x3F0000 | 64 KiB | 崩溃转储 |

已是上表布局时，确认实际 USB 串口后分别运行：

    PORT=/dev/cu.usbmodemXXXX  # 改成实际端口；Windows 可用 COM3 等
    pio run -e makergo_esp32c3_supermini -t upload --upload-port "$PORT"
    pio run -e makergo_esp32c3_supermini -t uploadfs --upload-port "$PORT"

第一条只写应用，第二条只写 Web。两者都先读分区表，不匹配就停止；不会修改用户数据、NVS 或引导程序。挂载失败不会自动清空持久分区。不要绕过分区检查，不要整片擦除。

<details>
<summary>旧双槽布局：备份、离线迁移及回滚</summary>

旧版 0x3B0000 的共享文件系统可能同时含网页和短信／日志；不能直接覆盖 Web。已启用安全启动、闪存加密或分区表与工具支持的旧布局不符时，停止并另找方案。

1. 确认同一块板和 4 MiB Flash，在 USB 下载模式下离线读整片 0x0–0x3FFFFF 至私人目录，建议读两遍比对 SHA-256。保持下载模式，防止读取后新短信或日志进入旧文件系统。
2. 在电脑上预演。以下 P 为构建目录，MK 为 PlatformIO 安装的 mklittlefs 路径：

       P=.pio/build/makergo_esp32c3_supermini
       MK="$HOME/.platformio/packages/tool-mklittlefs/mklittlefs"
       python3 script/flash_layout.py check "$P/partitions.bin"
       python3 script/flash_layout.py migrate --backup /private/path/legacy-full.bin \
         --table "$P/partitions.bin" --app "$P/firmware.bin" --web "$P/littlefs.bin" \
         --mklittlefs "$MK" --output /private/path/linkhub-migration

   工具不操作设备：离线分离已知网页资源与持久数据、逐文件校验并生成 SHA-256 和回滚清单。无法可靠解包时停止，不用空镜像替代；备份内含凭据与消息，请妥善保管。

3. 确认预演和回滚材料均可用后，按生成的 manifest.json 中 migrationTableLast 逐段 USB 写入、校验，最后才写 0x8000 分区表并复位。保留原引导程序、NVS 和崩溃转储；在中途中断时不要尝试启动混合布局。开机确认 Web、登录、Wi-Fi 和历史记录。
4. 回滚用同一块板的 rollbackTableLast：恢复旧应用槽与共享文件系统、旧 otadata，最后恢复旧分区表。迁移后新增短信和日志不会自动合并，回滚前应备份新的 userdata。

全新空白板不需要旧数据迁移。需要为本目标分别写入匹配的引导程序、分区表、应用、Web 和空的 userdata（mklittlefs 块 4096、页 256、容量 851968 字节），不是用合并镜像覆盖已有设备。本说明中的普通上传不会为你初始化分区表。

</details>

## 来源与许可

LinkHub 基于 [maxming2333/esp32-sms-forwarding](https://github.com/maxming2333/esp32-sms-forwarding)，其上游为 [chenxuuu/sms_forwarding](https://github.com/chenxuuu/sms_forwarding)。感谢两项目的贡献者。项目许可见 [MIT LICENSE](LICENSE)，保留了原始 Copyright (c) 2025 chenxuuu 及许可声明；第三方组件仍适用各自许可。

- 仓库内的 [PDUlib 0.5.11](https://github.com/mgaman/PDUlib/tree/0.5.11) 由 David Henry 编写，包含 LinkHub 所继承的 DCS 暴露和解析修订；适用 [GNU LGPL 2.1](lib/pdulib/LICENSE.txt)，保留库源码及原声明。
- Bark 的公开根证书来自 Mozilla 的信任列表，经 [certifi](https://github.com/certifi/python-certifi) 分发，保留其 [MPL 2.0 声明](licenses/certifi-ca-NOTICE.txt)。项目不包含证书私钥。
- PlatformIO 会另行获取 Arduino-ESP32、ESPAsyncWebServer、AsyncTCP 和 ArduinoJson 等依赖；请查看其各自的许可和通知。本候选只准备源码，不包含固件二进制。若另行分发静态链接固件，需有单独的第三方通知及对应源码／可重链接材料核对。
