const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const { chromium } = require("playwright");

const routes = {
  "/": "index.html", "/agents": "agents.html", "/push": "push.html",
  "/settings": "settings.html", "/mobile": "mobile.html", "/wifi": "wifi.html",
  "/sms": "sms.html", "/tools/diagnostics": "tools-diagnostics.html",
  "/tools/maintenance": "tools-maintenance.html", "/tools/ota": "tools-ota.html",
  "/shared.css": "shared.css", "/shared.js": "shared.js"
};
const fakeSecret = "fixture_key_never_put_into_agent_prompt";
const status = { ok: true, status: "ok", ip: "192.0.2.10", wifiConnected: true, simStateLabel: "就绪", carrier: "测试运营商", firmware: "fixture", ready: true, autoSelect: true, pushEnabled: 1, pushCount: 2, storage: { used: 0, total: 262144 }, uptime: 17 };
let fly = false, createCount = 0, key;
const server = http.createServer(async (req, res) => {
  const u = new URL(req.url, "http://localhost");
  const file = routes[u.pathname];
  if (file) {
    const type = file.endsWith(".js") ? "application/javascript" : file.endsWith(".css") ? "text/css" : "text/html";
    res.writeHead(200, { "Content-Type": type + "; charset=utf-8" });
    res.end(fs.readFileSync("data/" + file)); return;
  }
  const j = (value, code = 200) => { res.writeHead(code, {"Content-Type":"application/json"}); res.end(JSON.stringify(value)); };
  switch (u.pathname) {
    case "/api/health": case "/api/status": case "/api/mobile": return j(status);
    case "/api/mobile/operators": return j({ok:true, operators:[], state:"idle"});
    case "/api/agents/info": return j({ok:true, ip:"192.0.2.10", webUrl:"http://192.0.2.10", apiBase:"http://192.0.2.10/api/v1"});
    case "/api/keys": {
      if (req.method === "POST") {
        createCount++;
        const parts = []; for await (const chunk of req) parts.push(chunk);
        const {name,scopes} = JSON.parse(Buffer.concat(parts));
        key = {id:"1",name,scopes,prefix:"fixture",createdAt:0};
        return j({ok:true,secret:fakeSecret,key},201);
      }
      if (req.method === "DELETE") {
        assert.equal(u.searchParams.get("id"),"1");
        key = undefined;
        return j({ok:true});
      }
      return j({ok:true, keys:key?[key]:[], maxKeys:8});
    }
    case "/api/keys/1": {
      assert.equal(req.method,"PUT");
      const parts = []; for await (const chunk of req) parts.push(chunk);
      const {name,scopes} = JSON.parse(Buffer.concat(parts));
      key = {...key,name,scopes};
      return j({ok:true,key});
    }
    case "/api/config/detail":
      if (u.searchParams.get("scope") === "push") return j({ok:true, pushRevision:1,pushCount:2,pushStrategy:0,pushChannels:[
        {enabled:true,type:2,name:"Bark fixture",url:"https://api.day.app/push",hasBarkDeviceKey:true,barkTtl:600,customBody:""},
        {enabled:true,type:1,name:"Webhook fixture",url:"https://fixture.invalid",customBody:""},
      ]});
      return j({ok:true,webUser:"fixture",wifiList:[]});
    case "/api/save": {
      const chunks=[]; for await (const chunk of req) chunks.push(chunk);
      return j({ok:true});
    }
    case "/api/blacklist": return j({ok:true,numbers:[]});
    case "/api/reboot": return j({ok:true,enabled:false,mode:0,hour:3,minute:0,intervalHours:24});
    case "/api/ota/status": return j({ok:true,state:"idle",currentVersion:"fixture"});
    case "/api/sms": return j({ok:true,items:[],sms:[],total:0,page:1,pages:1});
    case "/api/tools/coredump/info": return j({ok:true,hasCoredump:false});
    case "/flight": {
      const act=u.searchParams.get("action");
      if (act==="on") fly=true;
      if (act==="off") fly=false;
      return j({ok:true,message:act==="query" ?
        "<table><tr><td>当前状态</td><td>Fixture</td></tr><tr><td>CFUN值</td><td>"+(fly?4:1)+"</td></tr></table>" : "完成"});
    }
    default: return j({ok:true});
  }
});

(async () => {
  await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
  const base = "http://127.0.0.1:" + server.address().port;
  let browser;
  try {
    const executablePath = process.env.LINKHUB_BROWSER_EXECUTABLE || undefined;
    browser = await chromium.launch({ executablePath, headless:true, args:["--no-sandbox"] });
    const errors = [];
    const page = await browser.newPage();
    page.on("pageerror", e => errors.push(String(e)));
    page.on("dialog", d => d.accept());
    const widths = [320,390,821,1440];
    for (const width of widths) {
      await page.setViewportSize({width,height:900});
      for (const path of Object.keys(routes).filter(x => !x.includes("."))) {
        await page.goto(base+path);
        const duplicateIds=await page.locator("body").evaluate(body=>{
          const ids=[...body.querySelectorAll("[id]")].map(e=>e.id);
          return ids.filter((x,i)=>ids.indexOf(x)!==i);
        });
        assert.deepEqual(duplicateIds, [], path);
        const dims=await page.evaluate(()=>[document.documentElement.scrollWidth,innerWidth]);
        assert(dims[0]<=dims[1]+1, JSON.stringify({path,width,dims}));
      }
    }

    await page.goto(base+"/push");
    await page.locator("#channelEditor").waitFor({state:"visible"});
    assert.equal(await page.locator("#barkDeviceKey").inputValue(), "");
    assert.equal(await page.locator("#barkOfficial").isVisible(),true);
    const pushBoxes=await page.locator("#pushForm fieldset > section").evaluateAll(els=>els.map(e=>{const r=e.getBoundingClientRect();return [Math.round(r.left),Math.round(r.width)];}));
    assert(pushBoxes.length===3 && pushBoxes.every(x=>x[0]===pushBoxes[0][0] && x[1]===pushBoxes[0][1]),"Push section edges");
    await page.locator("#channelPicker").getByText(/Webhook fixture/).click();
    assert.equal(await page.locator("#barkOfficial").isVisible(),false);

    await page.goto(base+"/settings");
    await page.waitForFunction(()=>document.querySelector("#webUser").value==="fixture");
    assert.equal(await page.locator("#webUser").inputValue(), "fixture");
    const bounds=await page.locator(".layout-pairs").first().locator(".card").evaluateAll(els => els.map(el => {const r=el.getBoundingClientRect(); return [Math.round(r.top),Math.round(r.bottom)];}));
    assert.deepEqual(bounds[0],bounds[1],"Settings desktop card edges");

    await page.goto(base+"/mobile");
    const flight = page.locator("#flightToggleBtn");
    await page.getByRole("button",{name:"开启飞行模式",exact:true}).waitFor();
    await flight.click();
    await page.getByRole("button",{name:"关闭飞行模式",exact:true}).waitFor();
    assert.equal(fly,true);
    await flight.click();
    await page.getByRole("button",{name:"开启飞行模式",exact:true}).waitFor();
    assert.equal(fly,false);

    await page.goto(base+"/agents");
    await page.waitForFunction(()=>document.querySelector("#probeApi").textContent.includes("192.0.2.10"));
    const mainUrl = "http://192.0.2.10";
    assert.equal(await page.locator(".section-flow > :first-child").getAttribute("id"),"connectionBanner");
    assert.equal(await page.locator("#probeWeb").innerText(),mainUrl);
    assert.equal(await page.locator("#probeApi").innerText(),mainUrl+"/api/v1");
    const boundsBanner = await page.locator("#connectionBanner").evaluate(e=>{
      const w=e.getBoundingClientRect().width;
      return [w,e.parentElement.getBoundingClientRect().width];
    });
    assert.deepEqual(boundsBanner,[boundsBanner[0],boundsBanner[0]],"full-width connection banner");
    assert.equal(await page.locator("#promptBox").isVisible(),false);
    await page.getByText("预览完整提示词",{exact:true}).click();
    await page.locator("#promptBox").waitFor();
    const prompt = await page.locator("#promptBox").inputValue();
    const skill = "http://192.0.2.10/skills/esp32-sms-forwarder/SKILL.md";
    assert.equal(await page.locator("#skillLink").getAttribute("href"),skill);
    assert.equal(await page.locator("#skillDl").getAttribute("href"),skill);
    assert(prompt.startsWith("设备地址：http://192.0.2.10\nAPI 基址：http://192.0.2.10/api/v1\nSkill 说明：" + skill));
    assert.match(prompt,/HTTP GET.*直接调用.*Bearer/s);
    assert.doesNotMatch(prompt,/sms_api[.]py|install[.]sh|curl.*\|.*sh/);
    await page.evaluate(() => { window.SMSF.copy = async value => { window.copiedFixtureText = value; }; });
    await page.getByRole("button",{name:"复制连接地址",exact:true}).click();
    assert.equal(await page.evaluate(() => window.copiedFixtureText), mainUrl);
    await page.getByRole("button",{name:"复制给 Agent",exact:true}).click();
    assert.equal(await page.evaluate(() => window.copiedFixtureText), prompt);
    await page.locator("#copySkillUrl").click();
    assert.equal(await page.evaluate(() => window.copiedFixtureText), skill);
    assert.equal(await page.locator("#scSend").isChecked(), false);
    await page.locator("#keyName").fill("fixture");
    await page.locator("#keySubmit").click();
    await page.locator("#copyKey").waitFor();
    assert.equal(createCount,1);
    assert(!(await page.locator("body").innerText()).includes(fakeSecret));
    await page.locator("#copyKey").click();
    assert.equal(await page.evaluate(() => window.copiedFixtureText),fakeSecret);
    assert(!((await page.locator("#promptBox").inputValue()).includes(fakeSecret)));
    await page.getByRole("button",{name:"编辑",exact:true}).click();
    await page.locator("#keyName").fill("Updated fixture");
    await page.locator("#scConfigRead").check();
    await page.getByRole("button",{name:"保存修改",exact:true}).click();
    await page.getByText("Updated fixture",{exact:true}).waitFor();
    assert(key.scopes.includes("config.read"));
    await page.getByRole("button",{name:"撤销",exact:true}).click();
    await page.getByText("还没有 API Key",{exact:true}).waitFor();
    await page.locator("#copyKey").waitFor({state:"hidden"});
    assert.doesNotMatch(await page.locator("main").innerText(), /\bpython\b|sms_api[.]py|install[.]sh/i);
    assert.equal(await page.locator("#promptBox").inputValue(),prompt);
    await page.route("**/api/agents/info",route=>route.fulfill({status:503,body:"offline fixture"}));
    await page.reload();
    assert.equal(await page.locator("#probeWeb").innerText(),base);
    await page.getByText("未能确认连通。",{exact:true}).waitFor();
    assert((await page.locator("#promptBox").inputValue()).startsWith("设备地址："+base));
    assert.deepEqual(errors,[]);
    console.log("PASS: ten pages at four widths, consistent card boundaries, channel-specific fields, airplane toggle", "and top address + direct HTTP/Skill clipboard, no plaintext Keys, create/edit/revoke");
  } finally {
    if(browser) await browser.close();
    server.close();
  }
})().catch(e=>{ console.error(e); process.exitCode=1; });
