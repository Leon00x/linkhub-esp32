# LinkHub

LinkHub 是 ESP32-C3 + ML307C 的局域网短信网关。支持在浏览器收发短信、推送到 Bark，以及通过带权限的 HTTP API 连接 Agent。

[打开 LinkHub 网页刷机](https://leon00x.github.io/linkhub-esp32/#install)

| 设备概览 | 短信中心 |
| --- | --- |
| ![LinkHub 设备概览（合成演示数据）](docs/images/overview.png) | ![LinkHub 短信中心（合成演示数据）](docs/images/sms.png) |

截图均为合成示例，号码已掩码。

**v1.0.0-rc.1 预发布**：[空白板安装包](https://github.com/Leon00x/linkhub-esp32/releases/download/v1.0.0-rc.1/LinkHub-d02cc8e-ESP32C3-ML307C-fresh-review.zip) · [保留数据更新包](https://github.com/Leon00x/linkhub-esp32/releases/download/v1.0.0-rc.1/LinkHub-d02cc8e-ESP32C3-ML307C-preserve-data-review.zip) · [对应源码与重建说明](https://github.com/Leon00x/linkhub-esp32/releases/download/v1.0.0-rc.1/LinkHub-d02cc8e-corresponding-source-review.zip) · [SHA-256](https://github.com/Leon00x/linkhub-esp32/releases/download/v1.0.0-rc.1/SHA256SUMS)。首次空白板网页刷写未做过真机验证。

## 网页刷机

仅用于 **ESP32-C3 SuperMini 兼容 4 MiB Flash + ML307C-DC-EM 一体板**的首次安装。**会清除设备原有数据**；已有设备要保留短信和设置，请用下面的 USB 命令行。

1. 用可传数据的 USB 线连接设备。在支持 Web Serial 的桌面浏览器（如 Chrome）打开[刷机页](https://leon00x.github.io/linkhub-esp32/#install)。
2. 确认接受清空设备，点击「网页刷机」，选择对应的 ESP32-C3 串口。
3. 在弹窗中点击安装，等待完成后重启，不要中途拔线。

只有检测到匹配且完整的固件，按钮才会启用。找不到串口时先确认数据线，关闭正在占用串口的程序；需要时按板卡说明安装驱动，或用 BOOT 和 RESET 进入下载模式。

## USB 命令行

此方法用于**更新已有 LinkHub**。下载本仓库源码，安装 [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html)，连上板卡后在源码根目录运行：

```sh
PORT=/dev/cu.usbmodemXXXX
pio run -e makergo_esp32c3_supermini -t upload --upload-port "$PORT"
pio run -e makergo_esp32c3_supermini -t uploadfs --upload-port "$PORT"
```

把端口换成实际值，Windows 例如 `COM3`。这两条命令会构建并更新应用和网页，保留短信和设置。**先备份；工具报不匹配就停止，不要强刷。** 只构建、不写入设备可运行 `pio run` 和 `pio run -t buildfs`。

## 刷完以后

1. 在隔离环境连接 LinkHub-AP，打开 [192.168.4.1](http://192.168.4.1/)，按[固件配置](src/config/config.h)中的初始管理员凭据登录并立即修改密码。
2. 保存 2.4 GHz Wi-Fi 后明确选择切换，再用设备的新地址访问控制台。
3. 在推送页保存通道后可发送测试通知；在 Agents 页复制接入提示词，Key 单独存入 Agent 的密钥设置。可直接读取 [SKILL.md](skills/esp32-sms-forwarder/SKILL.md)。

控制台和 Agent API 使用明文 HTTP，只在可信局域网使用，不能暴露到公网。部分非官方推送连接器未校验证书，不要用于敏感内容。Linux/macOS/Windows 的端口名称不同；LTE 注册不代表短信一定送达，所测 ML307C-DC-EM 固件不提供来电提醒。

## 来源与许可

LinkHub 基于 [maxming2333/esp32-sms-forwarding](https://github.com/maxming2333/esp32-sms-forwarding)，其上游为 [chenxuuu/sms_forwarding](https://github.com/chenxuuu/sms_forwarding)。感谢两项目的贡献者。项目许可见 [MIT LICENSE](LICENSE)，保留了原始 Copyright (c) 2025 chenxuuu 及许可声明；第三方组件仍适用各自许可。

- 仓库内的 [PDUlib 0.5.11](https://github.com/mgaman/PDUlib/tree/0.5.11) 由 David Henry 编写，包含 LinkHub 所继承的 DCS 暴露和解析修订；适用 [GNU LGPL 2.1](lib/pdulib/LICENSE.txt)，保留库源码及原声明。
- Bark 的公开根证书来自 Mozilla 的信任列表，经 [certifi](https://github.com/certifi/python-certifi) 分发，保留其 [MPL 2.0 声明](licenses/certifi-ca-NOTICE.txt)。项目不包含证书私钥。
- PlatformIO 会另行获取 Arduino-ESP32、ESPAsyncWebServer、AsyncTCP 和 ArduinoJson 等依赖；请查看其各自的许可和通知。固件若随版本提供，请一并查看该版本的第三方通知和对应源码。
