// The tagged npm release is used by the public ESP Web Tools integration.
// No access to navigator.serial is requested from this file.
const installerModule = "https://unpkg.com/esp-web-tools@10.1.0/dist/web/install-button.js?module";
const manifestUrl = new URL("./firmware/manifest.json", location.href);
const bundleUrl = new URL("./firmware/LinkHub-ESP32C3-ML307C-review.zip", location.href);
const expectedLayout = new Map([
  ["parts/bootloader.bin", 0x0],
  ["parts/partitions.bin", 0x8000],
  ["parts/firmware.bin", 0x10000],
  ["parts/userdata-empty.bin", 0x2e0000],
  ["parts/littlefs.bin", 0x3b0000]
]);

const $ = id => document.getElementById(id);
const status = $("installStatus");
const gate = $("installGate");
const consent = $("installConsent");
const installer = $("serialInstaller");
const host = $("installerHost");
const button = $("serialButton");
const download = $("downloadBundle");
const isServed = /^(https?):$/.test(location.protocol);
let modulePromise;
let version;
let ready = false;

const messages = {
  checking: ["正在检查浏览器及固件…", "Checking your browser and the firmware…"],
  unavailable: ["网页刷机暂不可用：本站尚未提供安装固件。已有设备可用下方 USB 命令行更新。", "Web installation is unavailable: no firmware is published here yet. For an existing device, use the USB command line below."],
  insecure: ["此页面不是安全环境。通过 HTTPS 打开，或使用下方 USB 命令行方式。", "This page is not in a secure context. Open it over HTTPS or use the USB command line below."],
  unsupported: ["当前浏览器不支持 Web Serial。换用受支持的桌面浏览器，或使用下方 USB 命令行方式。", "This browser does not support Web Serial. Switch to a supported desktop browser or use the USB command line below."],
  available: [() => "ESP32-C3 安装固件可用 · " + version + "。请先确认同意清空设备。", () => "ESP32-C3 installation firmware available · " + version + ". Confirm that this device may be erased."],
  invalid: ["未找到完整且匹配的本地初装固件。不会打开串口，请使用完整评审包或 USB 命令行方式。", "A complete matching firmware bundle could not be found. No serial port will be opened. Use the complete review bundle or the USB command line."],
  loading: ["正在加载浏览器安装组件，不会打开串口。", "Loading the browser installer. No serial port will be opened."],
  ready: ["准备就绪。点击「网页刷机」选择设备串口。", "Ready. Click Web installer to choose your device's serial port."],
  component: ["无法加载浏览器安装组件，请检查网络后再试，或使用 USB 命令行方式。", "The browser installer could not load. Check your connection and retry, or use the USB command line."]
};
let statusKey = "checking";

function renderStatus() {
  const message = messages[statusKey][document.documentElement.lang === "en" ? 1 : 0];
  status.textContent = typeof message === "function" ? message() : message;
}

function announce(key, state) {
  statusKey = key;
  renderStatus();
  status.dataset.state = state;
}

function initializeSitePreferences() {
  const root = document.documentElement;
  const language = $("languageToggle");
  const theme = $("themeToggle");
  const systemTheme = matchMedia("(prefers-color-scheme: dark)");
  const attrs = [...document.querySelectorAll("[data-aria-label-en], [data-alt-en]")].map(node => {
    const name = node.hasAttribute("data-alt-en") ? "alt" : "aria-label";
    return {node, name, zh: node.getAttribute(name), en: node.getAttribute("data-" + name + "-en")};
  });
  const description = document.querySelector('meta[name="description"]');
  const descriptionZh = description.content;
  const save = (key, value) => { try { localStorage.setItem("linkhub-site-" + key, value); } catch {} };

  function update() {
    const en = root.lang === "en";
    const dark = root.dataset.theme ? root.dataset.theme === "dark" : systemTheme.matches;
    root.dataset.appearance = dark ? "dark" : "light";
    for (const {node, name, zh, en: english} of attrs) node.setAttribute(name, en ? english : zh);
    document.title = en ? "LinkHub · Open-source local SMS gateway" : "LinkHub · 开源局域网短信网关";
    description.content = en ? "Send and receive SMS in your browser, manage your LinkHub gateway, or grant an agent access." : descriptionZh;
    language.setAttribute("aria-label", en ? "切换到中文" : "Switch to English");
    language.title = en ? "切换到中文" : "Switch to English";
    theme.setAttribute("aria-label", en ? "Dark mode" : "夜间模式");
    theme.setAttribute("aria-pressed", String(dark));
    theme.title = en ? (dark ? "Switch to light mode" : "Switch to dark mode") : (dark ? "切换到日间模式" : "切换到夜间模式");
    const installAction = en ? "Web installer" : "网页刷机";
    button.textContent = installAction;
    document.querySelector(".serial-placeholder").textContent = installAction;
    renderStatus();
  }

  language.addEventListener("click", () => {
    root.lang = root.lang === "en" ? "zh-CN" : "en";
    save("language", root.lang);
    update();
  });
  theme.addEventListener("click", () => {
    root.dataset.theme = root.dataset.appearance === "dark" ? "light" : "dark";
    save("theme", root.dataset.theme);
    update();
  });
  systemTheme.addEventListener("change", update);
  update();
  language.parentElement.hidden = false;
}
initializeSitePreferences();

async function readForWebsite(url, options = {}) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 8000);
  try {
    return await fetch(url, {
      cache: "no-store", credentials: "same-origin", redirect: "error", signal: controller.signal, ...options
    });
  } finally {
    clearTimeout(timer);
  }
}

function validateManifest(manifest) {
  if (!manifest || typeof manifest.version !== "string" || !manifest.version.trim() ||
      manifest.new_install_skip_erase === true || manifest.new_install_prompt_erase === true ||
      !Array.isArray(manifest.builds) || manifest.builds.length !== 1) throw Error("manifest");
  const [build] = manifest.builds;
  if (build.chipFamily !== "ESP32-C3" || !Array.isArray(build.parts) || build.parts.length !== expectedLayout.size) {
    throw Error("board");
  }
  const seen = new Set();
  const versionPrefix = /^[A-Za-z0-9][A-Za-z0-9_.-]{0,79}$/.test(manifest.version) &&
    !manifest.version.includes("..") ? manifest.version + "/" : "";
  let firstPrefix;
  for (const part of build.parts) {
    if (!part || typeof part.path !== "string") throw Error("layout");
    const prefix = versionPrefix && part.path.startsWith(versionPrefix) ? versionPrefix : "";
    const path = part.path.slice(prefix.length);
    if ((firstPrefix !== undefined && firstPrefix !== prefix) ||
        !expectedLayout.has(path) || seen.has(path) || expectedLayout.get(path) !== part.offset) {
      throw Error("layout");
    }
    firstPrefix = prefix;
    seen.add(path);
  }
  return build.parts;
}

async function fileExists(url) {
  try {
    const r = await readForWebsite(url, {method: "HEAD"});
    return r.ok && !/^text\/html\b/i.test(r.headers.get("Content-Type") || "");
  } catch {
    return false;
  }
}

async function initialize() {
  if (document.documentElement.dataset.firmwareRelease === "disabled") {
    announce("unavailable", "unavailable");
    return;
  }
  if (isServed) {
    fileExists(bundleUrl).then(found => { download.hidden = !found; });
  }
  if (!isServed || !window.isSecureContext) {
    announce("insecure", "error");
    return;
  }
  if (!("serial" in navigator)) {
    announce("unsupported", "error");
    return;
  }
  try {
    const response = await readForWebsite(manifestUrl);
    if (response.status === 404) {
      announce("unavailable", "unavailable");
      return;
    }
    if (!response.ok) throw Error("manifest unavailable");
    const manifest = await response.json();
    const parts = validateManifest(manifest);
    const available = await Promise.all(parts.map(part => fileExists(new URL(part.path, manifestUrl))));
    if (available.includes(false)) throw Error("part unavailable");
    version = manifest.version;
    installer.setAttribute("manifest", manifestUrl.href);
    ready = true;
    gate.disabled = false;
    announce("available", "ready");
  } catch {
    announce("invalid", "error");
  }
}

consent.checked = false;
consent.addEventListener("change", async () => {
  button.disabled = true;
  host.hidden = true;
  if (!ready) return;
  if (!consent.checked) {
    announce("available", "ready");
    return;
  }
  announce("loading", "loading");
  try {
    if (!modulePromise) {
      modulePromise = import(installerModule).catch(error => {
        modulePromise = null;
        throw error;
      });
    }
    await modulePromise;
    if (!customElements.get("esp-web-install-button")) throw Error("component unavailable");
    if (!consent.checked) return;
    button.disabled = false;
    host.hidden = false;
    announce("ready", "ready");
  } catch {
    consent.checked = false;
    announce("component", "error");
  }
});
// BFCache can restore a checked checkbox. Always require fresh consent before any picker.
window.addEventListener("pageshow", event => {
  if (!event.persisted) return;
  consent.checked = false;
  button.disabled = true;
  host.hidden = true;
});
initialize();
