---
name: esp32-sms-forwarder
description: Use the LinkHub HTTP API on a trusted LAN to check device status, read or send SMS, and manage explicitly authorized device settings. Read this file, then make HTTP requests directly.
---

# LinkHub HTTP API

从提示词复制设备地址和 API 基址（形如 `http://<设备地址>/api/v1`）。公开的 `GET /skills/esp32-sms-forwarder/SKILL.md` 可直接读取；只有实际 API 调用才需要 Bearer Key。Agent 的运行环境必须能访问设备的局域网或配网热点，不是浏览器能打开就代表云端 Agent 也能访问。设备只提供 HTTP，流量未加密；只在可信网络或可信私有通道中使用，不要把设备暴露到公网。

## 创建 Key 和鉴权

1. 在浏览器登录 LinkHub 管理控制台，打开侧栏 **Agents**（`/agents`）。在生成 Key 的表单里填写名称、勾选所需权限，再点击 **生成 Key**。只验证连接勾 `device.read` 即可；需要看短信再勾 `sms.read`。默认勾选这两个读权限，发送和配置权限默认不开启。
2. 点击 **复制完整 Key**，立即存入 Agent 的密钥设置或注入运行环境变量 `SMS_FORWARDER_API_KEY`。完整 Key 仅可在创建后当次界面中复制，页面不会显示明文。不要把真实 Key 放进聊天、代码、Skill、URL、日志或截图。
3. 向设备的 API 请求添加 `Authorization: Bearer <运行环境中的 Key>`。不用网页登录 Cookie 或管理员密码。JSON 写请求使用 `Content-Type: application/json`；不要把 Authorization 随跳转转发给其他地址。
4. 在 **已有 Key** 中可编辑名称/权限（原 Key 不变）或 **撤销**（立即失效）。真实 Key 遗失或泄漏时撤销并重建；Agent Bearer Key 本身不能管理 Key。

先做一次只读连通性测试（`LINKHUB_URL` 已设为设备地址，不含 `/api/v1`；Key 由运行环境提供）：

```sh
curl --silent --show-error --fail-with-body --max-time 10 \
  --header "Authorization: Bearer ${SMS_FORWARDER_API_KEY}" \
  "${LINKHUB_URL%/}/api/v1/status"
```

## 设备与短信接口

| 方法 | 路径 | 权限 | 用途与参数 |
| --- | --- | --- | --- |
| GET | `/api/v1/status` | `device.read` | 固件版本、Wi‑Fi/SIM 摘要、能力和存储；无参数。数据模组不支持语音和来电通知。 |
| GET | `/api/v1/sms` | `sms.read` | 短信历史。可选 `direction=all\|inbound\|outbound`、`limit=1..50`，及较旧页游标 `cursor`（或 `before`）或增量游标 `after`；三者不要混用。 |
| GET | `/api/v1/sms/{id}` | `sms.read` | 按列表中的 ID 查看单条短信全文，例如 `/api/v1/sms/00000001`。 |
| POST | `/api/v1/sms/send` | `sms.send` | 通过设备 SIM 发送短信。JSON 例：`{"to":"+12025550102","text":"示例内容"}`。仅在用户明确同意后调用。 |

读入站短信示例：`GET /api/v1/sms?direction=inbound&limit=20`。用 `data.nextCursor` 取旧页，或保存 `data.nextAfter` 并传入 `after` 取新消息。列表正文是预览；`truncated: true` 时查询单条。`accepted` 只表示模组接受发送，不表示送达；`persisted` 表示是否记录历史。超时或 502 后先检查发件历史，不要自动重发。

## 设备配置接口

以下路径都在 `/api/v1/config/` 下。GET 需要 `config.read`，普通 POST 需要 `config.write`；两项独立授予。修改前应得到用户明确授权。POST 接受非空 JSON 对象，例如向 `/api/v1/config/general` 传 `{"remark":"LinkHub"}`。

| 后缀 | 方法 / 权限 | 用途及可写字段 |
| --- | --- | --- |
| `general` | GET / POST（读取 / 写入） | 设备备注和功能开关：`remark`、`simNotifyEnabled`、`dataTraffic`、`logFileEnabled`、`thinModeEnabled`。 |
| `reboot` | GET / POST（读取 / 写入） | 定时重启，不是立即重启：`enabled`、`mode`（0 每日、1 间隔）、`hour`、`minute`、`intervalHours`。 |
| `push` | GET / POST（读取 / 写入） | 普通推送设置：`revision`、`strategy`、已有 `channels`（`index`、`name`、`enabled`、`retryOnFail`；官方 Bark 行可选 `barkGroup`、`barkTtl`）；不接受 URL。 |
| `push/bark` | POST（`config.notify`） | 提供 `revision`、官方 Bark 通道的 `index` 和要替换的 `deviceKey`。 |
| `push/telegram` | POST（`config.notify`） | 仅写已有官方 Telegram 通道，提供 `revision`、`index`，另提供 `chatId` 和/或 `botToken`。 |
| `blacklist` | GET / POST（读取 / 写入） | 替换 `numbers` 数组，最多 20 个。 |
| `wifi` | GET / POST（读取 / 写入） | 保存 `wifiList`（`ssid`，以及可选 `password` 或 `open`），不会强制切换当前 Wi‑Fi。 |
| `wifi/trial` | GET（`config.read`） | 按保存响应中的 `trialId` 对照查询保存结果，不触发新的操作。 |
| `mobile` | GET / POST（读取 / 写入） | 读取或应用运营商选择：`mode=auto\|manual`；手动需 5–6 位 `operator`，可选 `name`。POST 返回 202 与 `operationId`；GET 轮询同 ID 的 `apply`，仅 `registered`/ `saved:true` 是确认已注册并保存；其他终态不得自动重试。 |

修改推送配置前先 GET `/api/v1/config/push`，使用返回的 `data.revision`。每次成功修改后重新读取；过期 revision 不会写入。修改通知目的地或凭证前，应另行明确确认，凭证只从用户批准的密钥库读取，不回显。Agent 接口不会返回 Wi‑Fi 密码或推送凭证，不支持管理员账号和 Key 管理、配置导入/导出、任意 Webhook、强制 Wi‑Fi 切换或原始 AT 命令。

## 响应和错误

- 状态/短信接口通常返回 `{"ok":true,"data":{…}}`，部分配置接口直接返回顶层字段；根据具体响应读取。异步 Wi‑Fi 保存返回 202，应用前不要误报成功。
- `401`：没有 Key、Key 错误或已撤销；`403`：Key 有效但权限不足。优先读取 JSON 的 `error.code` 和 `error.message`，不要向用户输出密钥。
- `400` / `422`：参数或正文错误；`404`：短信 ID 或接口不存在；`409`：操作冲突或暂忙；`415`：配置写入不是 JSON；`503`：SIM 或相关服务尚未就绪。网络不可达时先验证 Agent 到设备地址的网络，不要改用公网转发凭证。
