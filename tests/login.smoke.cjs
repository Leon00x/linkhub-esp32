const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const { chromium } = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");

const postBodies = [];
let expire = false;
let sameOriginHeader;
const server = http.createServer(async (req, res) => {
  const url = new URL(req.url, "http://localhost");
  const redirect = (to, cookie) => {
    res.writeHead(303, { Location: to, ...(cookie ? { "Set-Cookie": cookie } : {}) });
    res.end();
  };
  const serve = (data, contentType = "text/html", status = 200) => {
    res.writeHead(status, { "Content-Type": contentType + "; charset=utf-8", "Cache-Control": "no-store" });
    res.end(data);
  };
  if (url.pathname === "/login") {
    if (req.method === "GET") {
      return serve(fs.readFileSync("data/login.html"));
    }
    let body = "";
    for await (const chunk of req) body += chunk;
    const params = new URLSearchParams(body);
    postBodies.push(params);
    const next = params.get("next") === "/wifi" ? "/wifi" : "/";
    if (params.get("username") !== "fixture-admin" || params.get("password") !== "fixture-pass-correct") {
      return redirect("/login?error=invalid&next=" + encodeURIComponent(next));
    }
    return redirect(next, "fixture_session=signed-in; HttpOnly; SameSite=Strict; Path=/");
  }
  if (url.pathname === "/logout" && req.method === "POST") {
    return redirect("/login", "fixture_session=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0");
  }
  if (url.pathname === "/shared.css") return serve(fs.readFileSync("data/shared.css"), "text/css");
  if (url.pathname === "/shared.js") return serve(fs.readFileSync("data/shared.js"), "text/javascript");
  if (url.pathname === "/api/check") {
    sameOriginHeader = req.headers["x-linkhub-request"];
    return expire ? serve('{"ok":false,"error":"authentication_required"}', "application/json", 401) :
      serve('{"ok":true}', "application/json");
  }
  if (!String(req.headers.cookie).includes("fixture_session=signed-in")) {
    return redirect("/login?next=" + encodeURIComponent(url.pathname));
  }
  const html = fs.readFileSync("data/wifi.html", "utf8");
  const shell = html.slice(0,html.indexOf('<main class="main">'));
  return serve(shell + '<main class="main"><h1>Fixture private console</h1></main><script src="/shared.js"></script></body></html>');
});

(async () => {
  await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
  const base = "http://127.0.0.1:" + server.address().port;
  let browser;
  try {
    browser = await chromium.launch({headless:true,
      ...(process.env.PLAYWRIGHT_CHANNEL ? {channel:process.env.PLAYWRIGHT_CHANNEL} : {}),
      ...(process.env.LINKHUB_BROWSER_EXECUTABLE ? {executablePath:process.env.LINKHUB_BROWSER_EXECUTABLE} : {}),
      args:["--no-sandbox"]});
    const page = await browser.newPage({viewport:{width:1360,height:900}});
    const errors = [];
    page.on("pageerror", e => errors.push(e.message));
    await page.goto(base + "/wifi");
    await page.waitForURL("**/login?next=%2Fwifi");
    const form = page.locator("#login-form");
    const user = page.getByLabel("账号");
    const pass = page.getByLabel("密码");
    assert.equal(await form.getAttribute("method"), "post");
    assert.equal(await form.getAttribute("action"), "/login");
    assert.equal(await user.getAttribute("autocomplete"), "username");
    assert.equal(await user.getAttribute("name"), "username");
    assert.equal(await pass.getAttribute("autocomplete"), "current-password");
    assert.equal(await pass.getAttribute("name"), "password");
    assert.equal(await pass.getAttribute("type"), "password");
    for (const width of [320, 390, 1360]) {
      await page.setViewportSize({width,height:800});
      assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
    }
    await user.focus();
    await page.keyboard.press("Tab");
    assert.equal(await pass.evaluate(e => e === document.activeElement), true);
    await user.fill("fixture-admin");
    await pass.fill("fixture-pass-invalid");
    await page.keyboard.press("Enter");
    await page.waitForURL("**/login?error=invalid&next=%2Fwifi");
    await page.getByRole("alert").waitFor();
    assert.match(await page.getByRole("alert").innerText(), /登录失败/);
    assert.equal(await pass.inputValue(), "");
    assert(!page.url().includes("fixture-pass"));
    assert.equal(postBodies[0].get("next"), "/wifi");
    await user.fill("fixture-admin");
    await pass.fill("fixture-pass-correct");
    await form.getByRole("button",{name:"登录",exact:true}).click();
    await page.waitForURL("**/wifi");
    await page.getByRole("heading",{name:"Fixture private console"}).waitFor();
    assert.equal((await page.context().cookies()).find(c => c.name === "fixture_session").httpOnly, true);
    assert.deepEqual(await page.evaluate(() => [localStorage.length, sessionStorage.length]), [0, 0]);
    await page.waitForFunction(() => !!window.SMSF);
    expire = true;
    await page.evaluate(() => { window.SMSF.api("/api/check").catch(() => {}); });
    await page.waitForURL("**/login?next=%2Fwifi");
    assert.equal(sameOriginHeader, "1");
    await user.fill("fixture-admin");
    await pass.fill("fixture-pass-correct");
    await form.getByRole("button",{name:"登录",exact:true}).click();
    await page.waitForURL("**/wifi");
    await page.setViewportSize({width:390,height:800});
    await page.getByRole("button",{name:"打开导航菜单",exact:true}).click();
    await page.getByRole("button",{name:"退出登录",exact:true}).click();
    await page.waitForURL("**/login");
    assert.equal((await page.context().cookies()).some(c => c.name === "fixture_session"), false);
    await page.goto(base + "/login?next=https%3A%2F%2Finvalid.example");
    assert.equal(await form.locator("input[name=next]").inputValue(), "/");
    assert.deepEqual(errors, []);
    console.log("PASS: native login/autocomplete, invalid retry, return path, expiry, mobile logout, no credential storage, 320/390/1360px");
  } finally {
    if (browser) await browser.close();
    server.close();
  }
})().catch(e => { console.error(e); process.exitCode = 1; });
