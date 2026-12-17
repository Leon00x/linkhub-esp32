(function () {
  var path = location.pathname.replace(/\/index\.html$/, "/");
  if (path.length > 1) path = path.replace(/\/+$/, "");
  if (!path) path = "/";

  // SVG path data is local, shared by navigation and the dashboard.
  var routes = [
    ["/", "概览", "M3 3h7v7H3z M14 3h7v7h-7z M3 14h7v7H3z M14 14h7v7h-7z"],
    ["/push", "推送通道", "M4 17h16l-2-3V9a6 6 0 0 0-12 0v5z M10 20q2 2 4 0"],
    ["/mobile", "移动网络", "M4 20v-3 M9 20v-8 M14 20V8 M19 20V3"],
    ["/wifi", "WiFi", "M2 8q10-9 20 0 M5 12q7-6 14 0 M8 16q4-4 8 0 M12 19v1"],
    ["/sms", "短信", "M3 5h18v13H9l-5 3v-3H3z M7 10h10 M7 14h6"],
    ["/agents", "Agents", "M12 3v4 M4 7h16v13H4z M9 12v2 M15 12v2 M2 12v3 M22 12v3"],
    ["/tools/diagnostics", "诊断与 AT", "M2 12h5l3-9 4 18 3-9h5"],
    ["/tools/ota", "固件版本", "M5 3h14v18H5z M8 8h8 M8 12h8 M8 16h4"],
    ["/tools/maintenance", "日志与维护", "M5 3h14v18H5z M9 8h6 M9 12h6 M9 16h4"],
    ["/settings", "系统设置", "M3 6h4m4 0h10 M3 12h11m4 0h3 M3 18h4m4 0h10 M7 4h4v4H7z M14 10h4v4h-4z M7 16h4v4H7z"]
  ];
  function icon(d) {
    return '<svg aria-hidden="true" width="19" height="19" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="' + d + '"/></svg>';
  }
  var side = document.createElement("aside");
  side.className = "sidebar";
  side.id = "sidebar";
  side.innerHTML =
    '<div class="row between"><a class="sb-brand" href="/">LinkHub<small>通信控制台</small></a>' +
    '<button class="sb-close" type="button" aria-label="关闭导航菜单">' + icon("M5 5l14 14 M19 5L5 19") + '</button></div>' +
    '<nav class="sb-nav" aria-label="主导航">' +
    routes.map(function (r) {
      var cardIcon = document.querySelector('.module-card[href="' + r[0] + '"] .module-icon');
      if (cardIcon) cardIcon.innerHTML = icon(r[2]);
      var section = r[0] === "/tools/diagnostics" ? '<div class="sb-section">工具箱</div>' : "";
      return section + '<a class="sb-link" href="' + r[0] + '"' +
        (path === r[0] ? ' aria-current="page"' : '') + '>' + icon(r[2]) + r[1] + '</a>';
    }).join("") + '<form class="sb-logout" method="post" action="/logout">' +
      '<button class="sb-logout-button" type="submit">' + icon("M10 4H4v16h6 M9 12h12 M17 8l4 4-4 4") +
      '退出登录</button></form></nav><div class="sb-foot">局域网管理界面</div>';

  var main = document.createElement("main");
  main.className = "main";
  while (document.body.firstChild) main.appendChild(document.body.firstChild);
  var overlay = document.createElement("div");
  overlay.className = "sb-overlay";
  overlay.id = "sbOverlay";
  var toggle = document.createElement("button");
  toggle.type = "button";
  toggle.className = "sb-toggle";
  toggle.id = "sbToggle";
  toggle.setAttribute("aria-label", "打开导航菜单");
  toggle.setAttribute("aria-controls", side.id);
  toggle.innerHTML = icon("M3 6h18 M3 12h18 M3 18h18") + "LinkHub";
  document.body.append(toggle, side, overlay, main);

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
  narrow.addEventListener("change", function () { setOpen(false); });
  toggle.addEventListener("click", function () { setOpen(true); });
  close.addEventListener("click", function () { setOpen(false); });
  overlay.addEventListener("click", function () { setOpen(false); });
  side.addEventListener("click", function (e) {
    if (e.target.closest("a")) setOpen(false);
  });
  document.addEventListener("keydown", function (e) {
    if (!side.classList.contains("open")) return;
    if (e.key === "Escape") setOpen(false);
    if (e.key !== "Tab") return;
    var first = side.querySelector("a"), last = side.querySelector(".sb-logout-button");
    if (e.shiftKey && document.activeElement === first) { e.preventDefault(); last.focus(); }
    if (!e.shiftKey && document.activeElement === last) { e.preventDefault(); first.focus(); }
  });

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
    var label = received ? "接收时间" : m.status === "failed" ? "发送尝试时间" : "发送时间";
    if (!clock) {
      clock = parseMessageTimestamp(m.timestamp);
      if (received && clock) label = "短信中心时间";
    }
    if (!clock) return { label: label, text: "不可用", iso: "" };
    var ref = now || new Date();
    var pad = function (n) { return String(n).padStart(2, "0"); };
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
          var next = routes.some(function (r) { return r[0] === path; }) ? path : "/";
          location.replace("/login?next=" + encodeURIComponent(next));
          throw new Error("请重新登录");
        }
        if (!resp.ok || !data || data.ok === false) {
          var msg = (data && data.error && (data.error.message || data.error)) || ("HTTP " + resp.status);
          throw new Error(msg);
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
      if (ctrl.signal.aborted) throw new Error("设备响应超时");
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
    notice: notice
  };
})();
