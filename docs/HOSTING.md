# 安装站预览与托管

本文件仅说明如何组装和验收静态安装站。[项目介绍与网页初装](https://leon00x.github.io/linkhub-esp32/)及 [v1.0.0-rc.1 固件](https://github.com/Leon00x/linkhub-esp32/releases/tag/v1.0.0-rc.1)已作为实验性预发布上线。未启用自动固件发布，空白板网页刷写尚未做过真机验证。**安装站只面向已确认型号的空白板评审，不能作为有数据设备的更新或迁移流程。** 有数据设备见 [USB 更新与分区](../README.md#usb-更新与分区)。

## 本机预览

先完成并审阅静态页面、截图与对应固件材料。输入结构为 `site/index.html`、`site/style.css`、`site/install.js`、两张合成截图（优先从 `site/images/{overview,sms}.png` 读取，否则使用仓库 `docs/images/`），以及 `site/firmware/manifest.json` 和其中指向的 `parts/*.bin`。可选的下载文件是已审阅的 `site/firmware/LinkHub-ESP32C3-ML307C-review.zip`。只有分段文件和清空后的空用户区模板可以作为安装输入，不能使用真机备份。

在仓库根目录运行（目标目录须尚不存在）：

```sh
python3 script/stage_web_host.py --site site --output /tmp/linkhub-install-preview
python3 -m http.server 8765 --bind 127.0.0.1 --directory /tmp/linkhub-install-preview
```

在同一台电脑的 Chrome 或 Edge 打开 `http://127.0.0.1:8765/`。本机回环地址可用于安全上下文下的 Web Serial 预览；不要绑定公网或做端口转发。只看页面和检查文件不需要接设备，不会刷机。[ESP Web Tools 安装说明](https://esphome.github.io/esp-web-tools/)

组装脚本只复制许可名单内的页面、合成图、固件分段和已审阅 ZIP，检查目标芯片、偏移、大小及相对路径。网页入口 `./firmware/manifest.json` 指向同源的 `firmware/<version>/parts/…`；每个版本目录另有固定版本的清单和 `SHA256SUMS`。不要覆盖同一版本目录的字节。可以验证：

```sh
cd /tmp/linkhub-install-preview/firmware/<version>
shasum -a 256 -c SHA256SUMS
```

## 发布顺序（需先批准）

1. **首选 GitHub Pages。** 在可公开的全新、已审阅仓库中，将上述静态目录作为 [GitHub Pages Actions 上传制品](https://docs.github.com/en/pages/getting-started-with-github-pages/using-custom-workflows-with-github-pages)。分支发布设置只支持仓库根目录或 `/docs`，不是 `site/`；不要把整个源码工作目录或备份拿去部署。若使用 Actions，先在独立的公开仓库设置 Pages 来源为 GitHub Actions，再用手动触发的工作流上传静态目录并部署；本仓库没有启用该工作流。发布后以 Pages 返回的 HTTPS 地址为准，不配置自定义域。
2. **备选 Cloudflare Pages。** 对同一个已审阅静态目录用 [Direct Upload](https://developers.cloudflare.com/pages/get-started/direct-upload/)（Dashboard 上传文件夹，或登录后手动执行 `wrangler pages deploy <静态目录> --project-name <获批项目名>`）。不用连接私有 GitHub 仓库、创建跨服务密钥或绑定自定义域。Free 的单个静态文件上限为 [25 MiB](https://developers.cloudflare.com/pages/platform/limits/)。使用部署回执给出的 `pages.dev` 地址。
3. 两种托管默认都不能当作私有文件分享方式。GitHub Free 支持公开仓库的 Pages；私有仓库须符合 [GitHub Pages 套餐条件](https://docs.github.com/en/pages/getting-started-with-github-pages)，且普通个人 Pages 发布并不把站变为私有。Cloudflare 的 [预览 Access](https://developers.cloudflare.com/pages/configuration/preview-deployments/#customize-preview-deployments-access) 单独设置，只保护预览地址，不自动保护生产 `pages.dev`。如一定要私有云预览，应另行获批，先验证未登录访问会拒绝，再上传低风险内容；否则使用本机预览。
4. 最后用未登录状态打开已获批站点，核对相对路径、HTTPS、清单及每段 SHA‑256，确认公共范围与批准内容一致，再把**实际验证过**的地址写入 README。未获得发布批准前，不翻转既有私库可见性、不启用部署、不上传正式 Release，也不登记域名。

## 发布包和浏览器下载

- GitHub Release ZIP 可作为人工下载入口，须是公开批准的发布、已获许可且与实际构建版本和 SHA‑256 匹配。草稿或私有 Release 不能当作公开页面的下载地址。标签与制品固定后再发布，有条件可以使用 [immutable releases](https://docs.github.com/en/code-security/concepts/supply-chain-security/immutable-releases)，避免发布后替换同名文件。
- 浏览器安装不依赖 GitHub Release 的 API、私有令牌、CORS 或 CDN 重定向：清单、分段和安装页同源托管，保留相对路径，即使 GitHub 项目站位于子路径也适用。要改成跨域读取，须另外验证实际清单、所有分段及跳转后资源的 CORS。 [ESP Web Tools 的跨域约束](https://esphome.github.io/esp-web-tools/)
- 公开的是**评审后批准的静态成品**，不把真机读出的 NVS、短信、日志、崩溃转储或整片闪存归档放进去。任何预编译固件公开前，都应单独核对 LGPL 对应源码／可重链接材料、第三方署名、配置安全提示及维护支持范围。网页安装只是空白板初始化；不要用浏览器安装按钮或空用户区镜像更新已有板。
