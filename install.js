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

function announce(text, state) {
  status.textContent = text;
  status.dataset.state = state;
}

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
    announce("经审核的浏览器初装固件尚未发布；目前可从源码构建，并通过 USB 命令行安装。", "unavailable");
    return;
  }
  if (isServed) {
    fileExists(bundleUrl).then(found => { download.hidden = !found; });
  }
  if (!isServed || !window.isSecureContext) {
    announce("此页面不是安全环境。通过 HTTPS 打开，或使用下方 USB 命令行方式。", "error");
    return;
  }
  if (!("serial" in navigator)) {
    announce("当前浏览器不支持 Web Serial。换用受支持的桌面浏览器，或使用下方 USB 命令行方式。", "error");
    return;
  }
  try {
    const response = await readForWebsite(manifestUrl);
    if (response.status === 404) {
      announce("经审核的浏览器初装固件尚未发布；目前可从源码构建，并通过 USB 命令行安装。", "unavailable");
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
    announce("本地 ESP32-C3 固件可用 · " + version + "。请先确认仅用于空白板。", "ready");
  } catch {
    announce("未找到完整且匹配的本地初装固件。不会打开串口，请使用完整评审包或 USB 命令行方式。", "error");
  }
}

consent.checked = false;
consent.addEventListener("change", async () => {
  button.disabled = true;
  host.hidden = true;
  if (!ready) return;
  if (!consent.checked) {
    announce("本地 ESP32-C3 固件可用 · " + version + "。请先确认仅用于空白板。", "ready");
    return;
  }
  announce("正在加载浏览器安装组件，不会打开串口。", "loading");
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
    announce("准备就绪。点击下方按钮才会打开浏览器设备选择器。", "ready");
  } catch {
    consent.checked = false;
    announce("无法加载浏览器安装组件，请检查网络后再试，或使用 USB 命令行方式。", "error");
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
