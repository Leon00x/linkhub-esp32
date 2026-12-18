const assert = require("node:assert/strict");
const path = require("node:path");
const { chromium } = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");
const assets = path.join(__dirname, "../data");
const origin = "http://linkhub.fixture";
const routes = {"/":"index.html","/wifi":"wifi.html","/push":"push.html","/tools/diagnostics":"tools-diagnostics.html"};

(async () => {
  const shell = process.env.LINKHUB_HEADLESS_SHELL;
  if (shell) assert(shell.endsWith("/chrome-headless-shell"), "Use the isolated Chromium headless shell");
  const b = await chromium.launch({headless:true, ...(shell ? {executablePath:shell} : {})});
  try {
    for (const width of [1280,390]) {
      const p = await b.newPage({viewport:{width,height:800}});
      p.setDefaultTimeout(4000); p.setDefaultNavigationTimeout(4000);
      let pending;
      const doc = [];
      async function stall(file, routeName) {
        let finish, started;
        const held = new Promise(resolve => { finish=resolve; });
        const request = new Promise(resolve => { started=resolve; });
        pending = {file, routeName, held, started};
        return {finish,request};
      }
      await p.route("**/*", async request => {
        const url = new URL(request.request().url());
        if (url.origin !== origin) return request.abort();
        if (request.request().resourceType() === "document") doc.push(url.pathname);
        if (pending && pending.file === url.pathname && pending.routeName === doc.at(-1)) {
          const hold=pending; pending=null; hold.started(); await hold.held;
        }
        const file=routes[url.pathname] || ({"/shared.js":"shared.js","/shared.css":"shared.css"})[url.pathname];
        return file ? request.fulfill({path:path.join(assets,file)}) : request.fulfill({json:{}});
      });
      await p.goto(origin + "/");
      await p.waitForFunction(()=>!document.querySelector("#sbToggle").disabled);
      assert.equal(await p.locator(".module-card .module-icon svg").count(),6);
      if (width===390) {
        await p.locator("#sbToggle").click();
        await p.locator(".sb-close").focus();
        await p.keyboard.press("Escape");
        assert.equal(await p.locator("#sbToggle").evaluate(e=>document.activeElement===e),true);
        assert.equal(await p.locator("#sbToggle").getAttribute("aria-expanded"),"false");
        await p.locator("#sbToggle").click();
        assert.equal(await p.locator("main").evaluate(e=>e.inert),true);
        let observe;
        const outgoing = new Promise(resolve => { observe = resolve; });
        await p.exposeFunction("observeDrawer", observe);
        await p.evaluate(() => document.addEventListener("click", event => {
          if (event.target.closest('a.sb-link[href="/wifi"]')) {
            window.observeDrawer(document.querySelector("#sbToggle").getAttribute("aria-expanded"));
          }
        }));
        const nav = await stall("/wifi","/wifi");
        const click=p.locator('a.sb-link[href="/wifi"]').click({noWaitAfter:true});
        await nav.request;
        assert.equal(await outgoing,"true");
        nav.finish();
        await click;
        await p.waitForURL(origin+"/wifi");
        await p.waitForFunction(()=>!document.querySelector("#sbToggle").disabled);
        assert.equal(await p.locator("#sbToggle").getAttribute("aria-expanded"),"false");
      } else {
        for (const route of ["/wifi","/push","/tools/diagnostics"]) {
          const hold=await stall("/shared.js",route);
          const click=p.locator('a.sb-link[href="'+route+'"]').click({noWaitAfter:true});
          await hold.request;
          await p.waitForURL(origin+route,{waitUntil:"commit"});
          const fresh=p.locator('main h1');
          await fresh.waitFor();
          assert.equal(await p.locator("aside.sidebar").isVisible(),true);
          assert.equal(await p.locator("aside a[aria-current=page]").getAttribute("href"),route);
          const before=await fresh.boundingBox();
          hold.finish();
          await click;
          await p.waitForFunction(()=>!document.querySelector("#sbToggle").disabled);
          const after=await fresh.boundingBox();
          assert.equal(before.x,after.x);
          assert.equal(before.y,after.y);
        }
        assert.deepEqual(doc, ["/","/wifi","/push","/tools/diagnostics"]);
      }
      assert.equal(await p.locator(".sb-logout").getAttribute("method"),"post");
      await p.close();
    }
    console.log("PASS: stable first-paint navigation and content before delayed shared.js; mobile drawer stays until navigation and closes with Escape");
  } finally { await b.close(); }
})().catch(e=>{console.error(e);process.exitCode=1;});
