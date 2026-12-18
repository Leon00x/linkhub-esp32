"""Build bilingual presentation-only markup; never translate live device/user values."""
from html import escape, unescape
import json
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
CJK = re.compile(r"[\u3400-\u9fff]")
PREFS = """<script>
(function () {
  var root = document.documentElement, storage;
  try { storage = localStorage;
    var lang = storage.getItem("linkhub-admin-language"), theme = storage.getItem("linkhub-admin-theme");
    if (lang === "en") root.lang = "en";
    if (theme === "light" || theme === "dark") root.dataset.theme = theme;
  } catch (_) {}
  window.LH = function (zh, en) { return root.lang === "en" ? en : zh; };
  function setup() {
    var buttons = document.querySelectorAll("[data-pref]");
    var darkSystem = matchMedia("(prefers-color-scheme: dark)");
    function refresh() {
      var en = root.lang === "en";
      var dark = root.dataset.theme ? root.dataset.theme === "dark" : darkSystem.matches;
      buttons.forEach(function (btn) {
        if (btn.dataset.pref === "language") {
          btn.textContent = en ? "中文" : "EN";
          btn.setAttribute("aria-label", en ? "切换到中文" : "Switch to English");
        } else {
          btn.setAttribute("aria-label", LH("夜间模式", "Dark mode"));
          btn.setAttribute("aria-pressed", String(dark));
          btn.title = dark ? LH("切换到日间模式", "Switch to light mode") : LH("切换到夜间模式", "Switch to dark mode");
        }
      });
      document.querySelectorAll("[data-lh-attrs]").forEach(function (node) {
        JSON.parse(node.dataset.lhAttrs).forEach(function (entry) {
          node.setAttribute(entry[0], en ? entry[2] : entry[1]);
        });
      });
      document.querySelectorAll("[data-lh-leaf]").forEach(function (node) {
        var text = JSON.parse(node.dataset.lhLeaf);
        node.textContent = en ? text[1] : text[0];
      });
    }
    buttons.forEach(function (btn) {
      btn.parentElement.hidden = false;
      btn.addEventListener("click", function () {
        var type = btn.dataset.pref;
        var value = type === "language" ? (root.lang === "en" ? "zh-CN" : "en") :
          (btn.getAttribute("aria-pressed") === "true" ? "light" : "dark");
        try { storage.setItem("linkhub-admin-" + type, value); } catch (_) {}
        if (type === "language") {
          // Reload so page-specific rendering and native confirmations use the same locale.
          // Never unexpectedly replay a form submission or discard an edited form.
          if (window.LHDIRTY && !confirm(LH("切换语言会重新加载页面，未保存的更改将丢失。继续？", "Changing language reloads the page. Discard unsaved changes?"))) {
            try { storage.setItem("linkhub-admin-language", root.lang); } catch (_) {}
            return;
          }
          if (storage) {
            try { if (storage.getItem("linkhub-admin-language") === value) { location.replace(location.href); return; } } catch (_) {}
          }
          root.lang = value;
        } else root.dataset.theme = value;
        refresh();
      });
    });
    document.addEventListener("input", function (event) {
      if (event.target.matches("input:not([data-pref]), textarea, select")) window.LHDIRTY = true;
    }, {passive: true});
    if (darkSystem.addEventListener) darkSystem.addEventListener("change", refresh);
    refresh();
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", setup, {once: true});
  else setup();
})();</script>"""
BUTTONS = '''
<div class="admin-prefs" hidden>
  <button class="admin-pref" type="button" data-pref="language" aria-label="Switch to English">EN</button>
  <button class="admin-pref" type="button" data-pref="theme" aria-label="夜间模式" aria-pressed="false">
    <svg width="17" height="17" viewBox="0 0 24 24" stroke="currentColor" stroke-width="1.6" fill="none" aria-hidden="true"><path class="pref-moon" d="M20.9 14.2A8.8 8.8 0 0 1 9.8 3.1a9 9 0 1 0 11.1 11.1Z"/><g class="pref-sun"><circle cx="12" cy="12" r="4"/><path d="M12 2v3m0 14v3M2 12h3m14 0h3M5 5l2 2m10 10 2 2M5 19l2-2M17 7l2-2"/></g></svg>
  </button>
</div>'''
BASE_STYLE = """<style>
html:not([lang="en"]) .lh-en, html[lang="en"] .lh-zh {display:none!important}
.admin-prefs[hidden] {display:none!important}
.admin-prefs {display:flex;align-items:center;gap:2px}
.admin-pref {display:inline-grid;place-items:center;min-width:44px;min-height:44px;padding:0 7px;border-radius:5px;background:transparent;color:inherit;border:0;font:600 12px/1 system-ui;cursor:pointer}
.admin-pref:hover {background:rgba(127,160,144,.12)}
.admin-pref[data-pref="language"]:hover {text-decoration:underline;text-underline-offset:3px}
.admin-pref:focus-visible {outline:2px solid currentColor;outline-offset:-3px}
.pref-sun,[aria-pressed=true] .pref-moon {display:none}
[aria-pressed=true] .pref-sun {display:inline}
</style>"""
LOGIN_STYLE = """<style>
.login-brand {display:flex;align-items:center;justify-content:space-between;gap:8px}
.login-brand .admin-pref {margin-top:0;width:auto;color:#365749;background:transparent}
.login-brand .admin-pref:hover {background:#dfede5}
:root[data-theme=dark] {color-scheme:dark;--login-bg:#111d18;--login-card:#1c2d24;--login-ink:#e8f2eb;--login-muted:#b0c8b8;--login-line:#425d4c;--login-highlight:#9cd4ad}
@media (prefers-color-scheme:dark) {
  :root:not([data-theme]) {color-scheme:dark;--login-bg:#111d18;--login-card:#1c2d24;--login-ink:#e8f2eb;--login-muted:#b0c8b8;--login-line:#425d4c;--login-highlight:#9cd4ad}
}
body {background:var(--login-bg,#f2f6f4);color:var(--login-ink,#1f2c25)}
main {background:var(--login-card,#fff);border-color:var(--login-line,#d9e3dc)}
.brand,.login-brand .admin-pref {color:var(--login-highlight,#365749)}
.login-brand .admin-pref:hover {background:var(--login-line,#dfede5)}
.sub,.hint {color:var(--login-muted,#596b61);border-color:var(--login-line,#d9e3dc)}
input:not([type=hidden]) {background:var(--login-bg,#fff);color:var(--login-ink,#1f2c25);border-color:var(--login-line,#bdccc2)}
</style>"""
ATTR = re.compile(r'\b(aria-label|placeholder|title|alt)="([^"]*)"')
TAG = re.compile(r'(<!--.*?-->|</?[a-zA-Z][^>]*>)', re.S)
LEAF = re.compile(r'(<(title|option)(?:\s[^>]*)?>)([^<]+)(</\2>)', re.I)
BLOCK = re.compile(r'(<(script|style|textarea|pre|code)\b[^>]*>)(.*?)(</\2>)', re.I | re.S)
def j(value):
    return json.dumps(value, ensure_ascii=False).replace("<", "\\u003c")


def build(html, dictionary, is_login):
    safe_blocks = []

    def attrs(piece):
        items = []
        for key, raw in ATTR.findall(piece):
            text = unescape(raw)
            en = dictionary.get(text.strip())
            if en:
                items.append([key, text, en])
        if not items:
            return piece
        cut = -2 if piece.endswith("/>") else -1
        return piece[:cut] + f' data-lh-attrs="{escape(j(items), quote=True)}"' + piece[cut:]

    def block(m):
        opening, _, body, closing = m.groups()
        safe_blocks.append(attrs(opening) + body + closing)
        return f"<!--LH-BLOCK-{len(safe_blocks)-1}-->"

    html = BLOCK.sub(block, html)

    def leaf(m):
        opening, tag, zh, closing = m.groups()
        en = dictionary.get(unescape(zh.strip()))
        if not en:
            return m.group()
        if tag.lower() == "option" and not re.search(r"\bvalue\s*=", opening):
            opening = opening[:-1] + f' value="{escape(unescape(zh.strip()), quote=True)}">'
        return opening[:-1] + f' data-lh-leaf="{escape(j([unescape(zh), en]), quote=True)}">' + zh + closing

    html = LEAF.sub(leaf, html)
    leaf_tags = []

    def shelter(m):
        leaf_tags.append(m.group())
        return f"<!--LH-LEAF-{len(leaf_tags)-1}-->"

    html = LEAF.sub(shelter, html)

    def localize(piece):
        if piece.startswith("<"):
            if piece.startswith(("</", "<!")):
                return piece
            return attrs(piece)
        raw = piece.strip()
        en = dictionary.get(unescape(raw)) if CJK.search(raw) else None
        if not en:
            return piece
        return piece[:len(piece)-len(piece.lstrip())] + (
            '<span class="lh-zh">' + raw + '</span><span class="lh-en" lang="en">'
            + escape(en) + '</span>') + piece[len(piece.rstrip()):]

    html = "".join(localize(x) for x in TAG.split(html))
    for n, value in enumerate(leaf_tags):
        html = html.replace(f"<!--LH-LEAF-{n}-->", value)
    for n, value in enumerate(safe_blocks):
        html = html.replace(f"<!--LH-BLOCK-{n}-->", value)
    html = html.replace('</head>', PREFS + BASE_STYLE + (LOGIN_STYLE if is_login else "") + '\n  </head>', 1)
    if is_login:
        html = html.replace('<div class="brand">LinkHub</div>', '<div class="login-brand"><div class="brand">LinkHub</div>' + BUTTONS + '</div>', 1)
    else:
        html = html.replace('</nav>', '</nav>' + BUTTONS, 1)
    return html


def stage_admin_i18n(source, staged):
    dictionary = {}
    for file in sorted(source.glob("i18n-*.json")):
        dictionary.update(json.loads(file.read_text(encoding="utf-8")))
        (staged / file.name).unlink()
    for page in staged.glob("*.html"):
        page.write_text(build(page.read_text(encoding="utf-8"), dictionary, page.name == "login.html"), encoding="utf-8")
