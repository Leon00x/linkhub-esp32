(function () {
  if (!window.LH) window.LH = function (zh) { return zh; };
  var side = document.getElementById("sidebar");
  var overlay = document.getElementById("sbOverlay");
  var toggle = document.getElementById("sbToggle");
  var main = document.querySelector("main.main");

  // Reuse navigation icon markup for the overview cards without rebuilding the shell.
  side.querySelectorAll(".sb-link").forEach(function (link) {
    var cardIcon = document.querySelector('.module-card[href="' + link.getAttribute("href") + '"] .module-icon');
    if (cardIcon) cardIcon.appendChild(link.querySelector("svg").cloneNode(true));
  });

  var narrow = matchMedia("(max-width: 820px)");
  var close = side.querySelector(".sb-close");
  function setOpen(open) {
    var restore = side.classList.contains("open") && narrow.matches;
    side.classList.toggle("open", open);
    overlay.classList.toggle("open", open);
    document.body.classList.toggle("drawer-open", open);
    toggle.setAttribute("aria-expanded", String(open));
    side.inert = narrow.matches && !open;
    main.inert = toggle.inert = open;
    if (open) close.focus();
    else if (restore) toggle.focus();
  }
  setOpen(false);
  toggle.disabled = false;
  window.addEventListener("pageshow", function (event) { if (event.persisted) setOpen(false); });
  narrow.addEventListener("change", function () { setOpen(false); });
  toggle.addEventListener("click", function () { setOpen(true); });
  close.addEventListener("click", function () { setOpen(false); });
  overlay.addEventListener("click", function () { setOpen(false); });
  document.addEventListener("keydown", function (e) {
    if (!side.classList.contains("open")) return;
    if (e.key === "Escape") setOpen(false);
    if (e.key !== "Tab") return;
    var first = side.querySelector(".sb-brand"), last = side.querySelector(".admin-pref:last-child") || side.querySelector(".sb-logout-button");
    if (e.shiftKey && document.activeElement === first) { e.preventDefault(); last.focus(); }
    if (!e.shiftKey && document.activeElement === last) { e.preventDefault(); first.focus(); }
  });

  // Exact known firmware UI messages only. Never apply to SMS, names,
  // raw AT/modem responses, provider content, logs, or machine-readable fields.
  var firmwareUi = {
    "未知": "Unknown",
    "未检测": "Not detected",
    "未插入": "Not inserted",
    "未插卡": "SIM not inserted",
    "已插入，未就绪": "Inserted, not ready",
    "已插卡，未就绪": "SIM inserted, not ready",
    "初始化中": "Initializing",
    "就绪": "Ready",
    "已就绪": "Ready",
    "初始化失败": "Initialization failed",
    "已连接": "Connected",
    "未连接": "Disconnected",
    "已激活": "Active",
    "未激活": "Inactive",
    "已注册": "Registered",
    "未注册": "Not registered",
    "未知的查询类型": "Unknown query type",
    "查询失败": "Query failed",
    "无法获取当前状态": "Could not read the current status",
    "未知操作": "Unknown operation",
    "已开启飞行模式 ✈️": "Airplane mode enabled ✈️",
    "已关闭飞行模式 🟢": "Airplane mode disabled 🟢",
    "正在扫描或切换运营商，请稍后重试": "A carrier scan or switch is in progress. Try again shortly.",
    "错误：请输入目标号码": "Enter a recipient number.",
    "错误：请输入短信内容": "Enter the message text.",
    "短信发送成功！": "SMS sent successfully.",
    "短信发送失败，请检查模组状态": "Sending failed. Check the modem status.",
    "远程 AT 会话进行中，请稍后重试": "A remote AT session is active. Try again shortly.",
    "SIM 串口忙，请稍后重试": "The SIM serial port is busy. Try again shortly.",
    "操作超时，未收到Ping结果": "Timed out waiting for a ping result.",
    "推送配置暂不可用": "Push settings are temporarily unavailable.",
    "推送配置尚未迁移或无法读取。未覆盖原配置，请先备份再检查 NVS 空间": "Push settings could not be read or have not been migrated. Existing settings were not overwritten. Back up before checking NVS space.",
    "JSON解析失败，请确认文件格式正确": "Could not parse the JSON. Check the file format.",
    "推送配置未导入；官方 Bark 通道的调整请在推送页完成": "Push settings were not imported. Configure official Bark channels on the Push page.",
    "配置导入成功，设备将在2秒后自动重启": "Configuration imported. The device will restart in 2 seconds.",
    "配置格式不兼容，未找到可识别的配置节": "Incompatible configuration format: no supported sections found.",
    "wifiList 超过最大限制（5条）": "wifiList has more than five entries.",
    "pushChannels 超过最大限制（10条）": "pushChannels has more than ten entries.",
    "请求格式错误": "Invalid request format.",
    "token无效或已过期，请重新获取": "The confirmation token was invalid or expired. Request a new one.",
    "配置已重置，设备将在2秒后自动重启": "Configuration reset. The device will restart in 2 seconds.",
    "设备将在2秒后重启": "The device will restart in 2 seconds.",
    "未找到 coredump 分区": "The coredump partition was not found.",
    "未发现可导出的 coredump（分区为空）": "No coredump is available to export.",
    "正在应用选网，暂不能扫描": "A carrier selection is being applied. Wait before scanning.",
    "SIM 尚未就绪，请等待网络注册完成后再扫描": "The SIM is not ready. Wait for network registration before scanning.",
    "缺少 JSON 请求体": "The JSON request body is missing.",
    "请求体不是有效 JSON 对象": "The request body is not a valid JSON object.",
    "已有运营商扫描或切换，请查看当前状态": "A carrier scan or switch is already in progress. Check its status.",
    "mode 仅支持 auto 或 manual": "mode must be auto or manual.",
    "请选择有效的运营商（PLMN 为 5 或 6 位数字）": "Select a valid carrier (PLMN must be 5 or 6 digits).",
    "SIM 尚未就绪，请等待初始化后再选网": "The SIM is not ready. Wait for initialization before selecting a carrier.",
    "模组拒绝或暂不支持运营商扫描": "The modem rejected the carrier scan or does not currently support it.",
    "运营商扫描超时，请确认 SIM 已注册后再试": "The carrier scan timed out. Confirm the SIM is registered before retrying.",
    "未解析到运营商列表，请稍后重试": "No carrier list could be read. Try again shortly.",
    "后台扫描任务创建失败": "Could not start a background scan.",
    "无法启动后台选网，未更改保存配置": "Could not start carrier selection. Saved configuration was not changed.",
    "正在后台执行选网，尚未确认注册": "Carrier selection is running in the background. Registration has not been confirmed.",
    "SIM 通讯尚未启动，请稍后重试": "SIM communication has not started. Try again shortly.",
    "SIM 卡未就绪，无法切换运营商": "The SIM is not ready to switch carriers.",
    "运营商 PLMN 代码格式错误": "Carrier PLMN code format is invalid.",
    "模组拒绝选网命令，请检查 SIM 状态后重试": "The modem rejected carrier selection. Check SIM status before retrying.",
    "未收到模组确认，未更改保存配置；实际驻网可能变化，请先检查状态，不要自动重试": "No modem confirmation. Saved settings were not changed, but the active network may have changed. Check its status before retrying.",
    "请求体不是有效 JSON": "The request body is not valid JSON.",
    "缺少wifiList数组": "The wifiList array is missing.",
    "请至少配置一条 WiFi": "Configure at least one Wi-Fi network.",
    "wifiList超过最大限制（5条）": "wifiList has more than five entries.",
    "请选择保存、验证或切换；不会默认切换网络": "Choose save, verify, or switch. The network will not switch automatically.",
    "wifiList 中包含无效条目": "wifiList contains an invalid entry.",
    "WiFi SSID 不能为空": "The Wi-Fi SSID must not be empty.",
    "WiFi SSID 最长 32 字节": "A Wi-Fi SSID can be at most 32 bytes.",
    "WiFi 列表中存在重复 SSID": "The Wi-Fi list contains duplicate SSIDs.",
    "WiFi 密码最长 64 字节": "A Wi-Fi password can be at most 64 bytes.",
    "请一次只修改并试连一个网络": "Change and test only one network at a time.",
    "待试连网络不在列表中": "The network to test is not in the list.",
    "WiFi 尚未就绪或试连参数无效": "Wi-Fi is not ready or the connection test parameters are invalid.",
    "正在扫描或试连，请稍后再试": "Scanning or testing a connection is in progress. Try again shortly.",
    "设备正在使用其他网络，不能无中断验证；可先只保存": "The device is using another network, so verification would interrupt it. You can save without switching.",
    "设备正在恢复网络，请等连接稳定或返回配网热点后再试": "The device is reconnecting. Wait for it to stabilize or return to the setup access point before retrying.",
    "正在试连，完成后再扫描": "A connection test is in progress. Scan after it finishes.",
    "WiFi 尚未初始化，请稍后重试": "Wi-Fi has not initialized. Try again shortly.",
    "短信不存在": "Message not found.",
    "短信 ID 格式错误": "Invalid SMS ID.",
    "SIM 模组尚未就绪": "The SIM modem is not ready.",
    "正在扫描或切换运营商，请稍后发送": "A carrier scan or switch is in progress. Send after it completes.",
    "已有短信正在发送，请稍后重试": "Another SMS is being sent. Try again shortly.",
    "短信已被模组接受": "The modem accepted the SMS.",
    "目标号码格式错误（仅支持数字和可选 + 前缀）": "Invalid number. Use digits and an optional leading +.",
    "短信正文不能为空": "Enter some message text.",
    "短信正文超过 3072 字节上限": "The message exceeds the 3,072-byte limit.",
    "按当前编码最多拆分为 10 段": "The current encoding allows up to ten segments.",
    "请求体超过大小限制": "Request body is too large.",
    "内存不足": "Not enough memory.",
    "name 长度必须为 1 到 32 字节": "Name must be from 1 to 32 bytes.",
    "scopes 至少包含一个有效权限": "Select at least one valid permission.",
    "最多保存 8 个有效 Key，请先撤销不用的 Key": "Up to eight API keys may be active. Revoke an unused key first.",
    "API Key 创建失败": "Could not create the API key.",
    "id 格式错误": "Invalid ID format.",
    "API Key 不存在或保存失败": "The API key was not found or could not be saved.",
    "API Key 不存在": "API key not found.",
    "制造商": "Manufacturer",
    "模组型号": "Modem model",
    "固件版本": "Firmware version",
    "信号强度 (RSRP)": "Signal strength (RSRP)",
    "信号质量 (RSRQ)": "Signal quality (RSRQ)",
    "原始数据": "Raw data",
    "本机号码": "Device number",
    "网络注册": "Network registration",
    "运营商": "Carrier",
    "数据连接": "Data connection",
    "连接状态": "Connection status",
    "当前SSID": "Current SSID",
    "信号强度": "Signal strength",
    "IP地址": "IP address",
    "网关": "Gateway",
    "子网掩码": "Subnet mask",
    "DNS服务器": "DNS server",
    "MAC地址": "MAC address",
    "WiFi信道": "Wi-Fi channel",
    "未注册，未搜索": "Not registered; not searching",
    "已注册，本地网络": "Registered on home network",
    "未注册，正在搜索": "Not registered; searching",
    "注册被拒绝": "Registration denied",
    "已注册，漫游": "Registered while roaming",
    "未存储或不支持": "Not stored or unsupported",
    "信号极好": "Excellent",
    "很好": "Very good",
    "良好": "Good",
    "一般": "Fair",
    "较弱": "Weak",
    "很差": "Very weak",
    "配置保存成功": "Configuration saved.",
    "定时重启配置保存成功": "Restart schedule saved.",
    "认证失败；原配置未改动": "Authentication failed. Existing settings were not changed."
  };
  function uiText(value) {
    if (document.documentElement.lang !== "en" || typeof value !== "string") return value;
    return Object.prototype.hasOwnProperty.call(firmwareUi, value) ? firmwareUi[value] : value;
  }

  function esc(s) {
    return String(s == null ? "" : s).replace(/[&<>"']/g, function (c) {
      return {"&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"}[c];
    });
  }
  function fmtBytes(n) {
    n = Number(n || 0);
    if (n >= 1048576) return (n / 1048576).toFixed(2) + " MB";
    if (n >= 1024) return (n / 1024).toFixed(1) + " KB";
    return n + " B";
  }
  function validEpoch(value) {
    if (typeof value === "string") {
      if (!/^\d{9,13}$/.test(value)) return null;
      value = Number(value);
    }
    if (!Number.isSafeInteger(value) || value <= 0) return null;
    var ms = value >= 1e11 ? value : value * 1000;
    // Reject an unsynced RTC (1970), uptime, and unrepresentable dates.
    var d = new Date(ms);
    return isNaN(d.getTime()) || d.getUTCFullYear() < 2000 || d.getUTCFullYear() > 2199 ? null : d;
  }

  function wallClock(y, mo, day, hh, mm, ss, frac, offset) {
    var ms = Date.UTC(y, mo - 1, day, hh, mm, ss, frac);
    var wall = new Date(ms);
    if (y < 2000 || y > 2199 || wall.getUTCFullYear() !== y || wall.getUTCMonth() !== mo - 1 ||
        wall.getUTCDate() !== day || wall.getUTCHours() !== hh || wall.getUTCMinutes() !== mm ||
        wall.getUTCSeconds() !== ss || Math.abs(offset) > 840) return null;
    return new Date(ms - offset * 60000);
  }

  function parseMessageTimestamp(value) {
    var epoch = validEpoch(value);
    if (epoch) return epoch;
    if (typeof value !== "string") return null;
    var s = value.trim();
    // ISO or firmware outbound format: YYYY-MM-DD HH:mm:ss+0800.
    var m = /^(\d{4})-(\d{2})-(\d{2})[T ](\d{2}):(\d{2})(?::(\d{2})(?:\.(\d{1,9}))?)?(Z|[+-]\d{2}:?\d{2})$/i.exec(s);
    var offset, z;
    if (m) {
      z = m[8].replace(":", "");
      if (z.toUpperCase() === "Z") offset = 0;
      else {
        if (Number(z.slice(3)) >= 60) return null;
        offset = (z[0] === "-" ? -1 : 1) * (Number(z.slice(1, 3)) * 60 + Number(z.slice(3)));
      }
      return wallClock(+m[1], +m[2], +m[3], +m[4], +m[5], +(m[6] || 0),
        Number(((m[7] || "") + "000").slice(0, 3)), offset);
    }
    // PDU decoder emits YYMMDDhhmmssQQ, including the semi-octet sign bit.
    // For a negative zone QQ tens may be punctuation: e.g. ':0' = -20 quarters.
    m = /^(\d{2})(\d{2})(\d{2})(\d{2})(\d{2})(\d{2})([0-?])(\d)$/.exec(s);
    if (!m) return null;
    z = m[7].charCodeAt(0) - 48;
    offset = ((z & 7) * 10 + Number(m[8])) * 15 * (z & 8 ? -1 : 1);
    return wallClock(2000 + Number(m[1]), +m[2], +m[3], +m[4], +m[5], +m[6], 0, offset);
  }

  function smsTime(m, now) {
    var received = m.direction === "inbound";
    var clock = validEpoch(m.storedAt);
    var label = received ? LH("接收时间", "Received") : m.status === "failed" ? LH("发送尝试时间", "Send attempted") : LH("发送时间", "Sent");
    if (!clock) {
      clock = parseMessageTimestamp(m.timestamp);
      if (received && clock) label = LH("短信中心时间", "SMS center time");
    }
    if (!clock) return { label: label, text: LH("不可用", "Unavailable"), iso: "" };
    var ref = now || new Date();
    var pad = function (n) { return String(n).padStart(2, "0"); };
    if (document.documentElement.lang === "en") {
      var hint = {month:"short",day:"numeric",hour:"2-digit",minute:"2-digit",hourCycle:"h23"};
      if (clock.getFullYear() !== ref.getFullYear()) hint.year = "numeric";
      return {label:label,text:new Intl.DateTimeFormat("en-GB", hint).format(clock),iso:clock.toISOString()};
    }
    var year = clock.getFullYear() !== ref.getFullYear() ? clock.getFullYear() + "年" : "";
    return { label: label, text: year + (clock.getMonth() + 1) + "月" + clock.getDate() + "日 " +
      pad(clock.getHours()) + ":" + pad(clock.getMinutes()), iso: clock.toISOString() };
  }
  function copy(text) {
    if (navigator.clipboard && window.isSecureContext) {
      return navigator.clipboard.writeText(text);
    }
    return new Promise(function (resolve, reject) {
      var previous = document.activeElement;
      var t = document.createElement("textarea");
      t.value = text;
      t.setAttribute("readonly", "");
      t.style.cssText = "position:fixed;top:0;left:0;width:2px;height:2px;padding:0;border:0;opacity:0.01;";
      document.body.appendChild(t);
      t.focus();
      t.select();
      t.setSelectionRange(0, t.value.length);
      try {
        if (document.execCommand("copy")) resolve();
        else reject(new Error("copy failed"));
      } catch (e) {
        reject(e);
      } finally {
        t.remove();
        if (previous && previous.focus) {
          try { previous.focus(); } catch (e) {}
        }
      }
    });
  }
  function api(url, options) {
    var request = new URL(url, location.href);
    var sameOrigin = request.origin === location.origin;
    if (sameOrigin) {
      options = Object.assign({}, options);
      var headers = new Headers(options.headers);
      headers.set("X-LinkHub-Request", "1");
      options.headers = headers;
    }
    return fetch(url, options).then(function (resp) {
      return resp.text().then(function (text) {
        var data;
        try { data = JSON.parse(text); } catch (e) { data = null; }
        if (sameOrigin && resp.status === 401 && data && data.error === "authentication_required") {
          var currentPath = location.pathname.replace(/\/index\.html$/, "/").replace(/\/+$/, "") || "/";
          var knownPath = Array.from(side.querySelectorAll(".sb-link")).some(function (link) {
            return link.getAttribute("href") === currentPath;
          });
          var next = knownPath ? currentPath : "/";
          location.replace("/login?next=" + encodeURIComponent(next));
          throw new Error(LH("请重新登录", "Please sign in again."));
        }
        if (!resp.ok || !data || data.ok === false) {
          var msg = (data && data.error && (data.error.message || data.error)) || ("HTTP " + resp.status);
          var error = new Error(uiText(msg));
          error.rawMessage = msg;
          if (data && data.error && data.error.code) error.code = data.error.code;
          throw error;
        }
        return data;
      });
    });
  }
  // Bound short, read-only requests. Never auto-retry a POST or long modem operation.
  async function read(url) {
    var ctrl = new AbortController();
    var timer = setTimeout(function () { ctrl.abort(); }, 8000);
    try {
      return await api(url, { signal: ctrl.signal, cache: "no-store" });
    } catch (e) {
      if (ctrl.signal.aborted) throw new Error(LH("设备响应超时", "The device did not respond in time."));
      throw e;
    } finally {
      clearTimeout(timer);
    }
  }
  function notice(el, kind, message) {
    if (typeof el === "string") el = document.getElementById(el);
    if (!el) return;
    if (!el.hasAttribute("role")) el.setAttribute("role", "status");
    el.className = "notice " + kind;
    el.textContent = message;
    el.style.display = "block";
  }

  window.SMSF = {
    esc: esc,
    fmtBytes: fmtBytes,
    smsTime: smsTime,
    copy: copy,
    api: api,
    read: read,
    uiText: uiText,
    notice: notice
  };
})();
