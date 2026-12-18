const assert=require("node:assert/strict");
const {readFile}=require("node:fs/promises");
const path=require("node:path");
const {chromium}=require(process.env.PLAYWRIGHT_PACKAGE||"playwright");
const {gunzipSync}=require("node:zlib");
const origin="http://linkhub.fixture";
const assets=process.env.LINKHUB_UNPACKED_WEB;
assert(assets,"Set LINKHUB_UNPACKED_WEB to the extracted buildfs output");
const routes={
  "/":"index", "/wifi":"wifi", "/sms":"sms", "/agents":"agents", "/mobile":"mobile", "/push":"push",
  "/tools/diagnostics":"tools-diagnostics", "/tools/ota":"tools-ota", "/tools/maintenance":"tools-maintenance", "/settings":"settings", "/login":"login"
};
const userValues = ["中文无线", "中文移动", "中文通道", "中文密钥", "中文短信正文"];
const status = {ok:true,ready:true,simStateLabel:"就绪",carrier:userValues[1],ip:"192.0.2.10",firmware:"fixture",wifiConnected:true,ssid:userValues[0],uptime:36,storage:{used:0,total:262144}};
const fixtureResponses = {
  "/api/status":status, "/api/health":status,
  "/api/wifi":{ok:true,wifiList:[{ssid:userValues[0],hasPassword:true}],connected:false,mode:"ap",ip:"192.0.2.10"},
  "/api/wifi/trial":{ok:true,state:"idle"},
  "/api/wifi/scan":{ok:true,state:"done",networks:[{ssid:userValues[0],secure:true,rssi:-47,channel:6}]},
  "/api/mobile":{...status,autoSelect:false,apply:{id:0,state:"idle",busy:false}},
  "/api/mobile/operators":{ok:true,state:"done",operators:[{code:"50212",name:userValues[1],available:true,status:1,act:7}]},
  "/api/mobile/apply":{ok:true,state:"idle"},
  "/flight":{ok:true,message:"<table><tr><td>当前状态</td><td>关闭</td></tr><tr><td>CFUN值</td><td>1</td></tr></table>"},
  "/api/agents/info":{ok:true,ip:"192.0.2.10",webUrl:"http://192.0.2.10",apiBase:"http://192.0.2.10/api/v1"},
  "/api/keys":{ok:true,maxKeys:8,keys:[{id:"1",name:userValues[3],scopes:["status:read"],prefix:"fixture",createdAt:0}]},
  "/api/sms":{ok:true,data:{messages:[{id:"T1",direction:"inbound",status:"received",address:"+12025550102",body:userValues[4],storedAt:1797540000}]}},
  "/api/config/detail":{ok:true,pushRevision:5,pushCount:1,pushStrategy:0,pushChannels:[{enabled:true,type:2,name:userValues[2],url:"https://api.day.app/push",hasBarkDeviceKey:true,barkTtl:0}],webUser:"fixture"},
  "/api/blacklist":{ok:true,numbers:[]},
  "/api/reboot":{ok:true,enabled:false,mode:0,hour:3,minute:0,intervalHours:24},
  "/api/ota/status":{ok:true,state:"idle",currentVersion:"fixture",message:"单应用布局仅支持安全 USB 更新"},
  "/api/tools/coredump/info":{ok:true,hasCoredump:false},
};
(async()=>{
  const shell=process.env.LINKHUB_HEADLESS_SHELL;
  if(shell) assert(shell.endsWith("/chrome-headless-shell"),"Use a dedicated headless shell");
  const browser=await chromium.launch({headless:true,...(shell?{executablePath:shell}:{})});
  try {
    const p=await browser.newPage({viewport:{width:1280,height:850},colorScheme:"light"});
    p.setDefaultTimeout(5000);
    const errors=[];p.on("pageerror",e=>errors.push(e.message));
    await p.route("**/*",async r=>{
      const u=new URL(r.request().url());
      if(u.origin!==origin)return r.abort();
      const fixture=routes[u.pathname] ? routes[u.pathname]+".html" : ({"/shared.js":"shared.js","/shared.css":"shared.css"})[u.pathname];
      if(fixture) return r.fulfill({
        contentType:fixture.endsWith(".html")?"text/html; charset=utf-8":fixture.endsWith(".js")?"application/javascript; charset=utf-8":"text/css",
        body:gunzipSync(await readFile(path.join(assets,fixture+".gz")))
      });
      return r.fulfill({json:fixtureResponses[u.pathname] || {ok:false,error:"fixture"}});
    });
    await p.goto(origin+"/");
    assert.equal(await p.locator("html").getAttribute("lang"),"zh-CN");
    assert.equal(await p.locator("h1").innerText(),"设备概览");
    async function preview(name) {
      const sidebar=p.locator("aside.sidebar");
      assert.equal(await sidebar.locator(".sb-foot").count(),0);
      const controls=await sidebar.locator(".admin-pref").evaluateAll(buttons=>buttons.map(btn=>{
        const r=btn.getBoundingClientRect(), style=getComputedStyle(btn);
        return {top:r.top,w:r.width,h:r.height,border:style.borderTopWidth};
      }));
      assert.equal(controls.length,2);
      assert.equal(controls[0].top,controls[1].top);
      assert(controls.every(x=>x.w>=44&&x.h>=44&&x.border==="0px"));
      if(process.env.LINKHUB_PREVIEW_DIR) await sidebar.screenshot({path:path.join(process.env.LINKHUB_PREVIEW_DIR,name+".png")});
    }
    await preview("sidebar-light");
    await p.getByRole("button",{name:"Switch to English"}).focus();
    await p.keyboard.press("Enter");
    await p.waitForFunction(()=>document.documentElement.lang==="en");
    await p.getByRole("button",{name:"Dark mode"}).click();
    assert.equal(await p.locator("html").getAttribute("data-theme"),"dark");
    assert.equal(await p.locator("body").evaluate(e=>getComputedStyle(e).backgroundColor),"rgb(17, 29, 24)");
    await p.mouse.move(1270,790);
    await preview("sidebar-dark");
    async function scan(label) {
      const residual=await p.evaluate(({userValues})=>{
        const zh=/[\u3400-\u9fff]/;
        const found=[];
        const walker=document.createTreeWalker(document.body,NodeFilter.SHOW_TEXT);
        for(let node; (node=walker.nextNode()); ) {
          const el=node.parentElement;
          if(!el||!el.checkVisibility()||el.closest("[data-pref=language],script,style"))continue;
          let value=node.nodeValue.trim();
          for(const literal of userValues) value=value.replaceAll(literal,"");
          if(zh.test(value))found.push(value);
        }
        for(const el of document.querySelectorAll("[title],[aria-label],[placeholder],img[alt],option")) {
          if(!el.checkVisibility() || el.matches("[data-pref=language]"))continue;
          for(const attr of ["title","aria-label","placeholder","alt"]){
            const value=el.getAttribute(attr);
            if(value&&zh.test(value)&&!userValues.includes(value))found.push(attr+": "+value);
          }
          if(el.matches("option")&&zh.test(el.text)&&!userValues.includes(el.text))found.push(el.text);
        }
        return [...new Set(found)];
      },{userValues});
      assert.deepEqual(residual,[],label);
    }
    const leaves=[];
    for(const route of Object.keys(routes)){
      await p.goto(origin+route);
      assert.equal(await p.locator("html").getAttribute("lang"),"en");
      assert.equal(await p.locator("html").getAttribute("data-theme"),"dark");
      const title=await p.locator("h1").innerText(); leaves.push([route,title]);
      assert.doesNotMatch(title,/[\u3400-\u9fff]/);
      assert(await p.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
      await p.waitForLoadState("networkidle");
      await scan(route);
    }
    await p.goto(origin+"/wifi");
    const firstNetwork=p.locator("#wifiEntry0");
    await firstNetwork.getByRole("button",{name:"Edit password",exact:true}).click();
    assert.match(await firstNetwork.innerText(),new RegExp(userValues[0]));
    await p.locator("#scanBtn").click();
    await p.waitForLoadState("networkidle");
    await scan("Wi-Fi editor and scan");
    await p.goto(origin+"/push");
    await p.locator("#barkAdvanced summary").click();
    assert.match(await p.locator("#channelPicker").innerText(),new RegExp(userValues[2]));
    await scan("Bark advanced options");
    await p.goto(origin+"/mobile");
    await p.locator("#scanBtn").click();
    await p.waitForLoadState("networkidle");
    await scan("Carrier scan");
    await p.goto(origin+"/agents");
    const agentKey=p.locator("#keyList");
    assert.match(await agentKey.innerText(),new RegExp(userValues[3]));
    await agentKey.getByRole("button",{name:"Edit",exact:true}).click();
    assert.equal(await p.locator("#keyName").inputValue(),userValues[3]);
    await scan("Agent key editor");
    await p.goto(origin+"/sms");
    await p.locator(".msg-body").first().waitFor();
    assert.equal(await p.locator(".msg-body").first().innerText(),userValues[4]);
    await scan("SMS list contains original message");
    await p.goto(origin+"/tools/maintenance");
    const confirm=p.waitForEvent("dialog");
    const clear=p.locator("#clearLogsBtn").click();
    const dialog=await confirm;
    assert.match(dialog.message(),/clear|delete/i);
    assert.doesNotMatch(dialog.message(),/[\u3400-\u9fff]/);
    await dialog.dismiss();
    await clear;
    await p.goto(origin+"/login?error=invalid&next=%2Fwifi");
    assert.doesNotMatch(await p.getByRole("alert").innerText(),/[\u3400-\u9fff]/);
    assert.equal(await p.locator("label[for=password]").innerText(),"Password");
    assert.equal(await p.locator("#password").getAttribute("autocomplete"),"current-password");
    await p.setViewportSize({width:390,height:800});
    await p.goto(origin+"/wifi");
    await p.locator("#sbToggle").click();
    await preview("sidebar-mobile-dark");
    await p.getByRole("button",{name:"Dark mode"}).click();
    assert.equal(await p.locator("html").getAttribute("data-theme"),"light");
    await p.getByRole("button",{name:"切换到中文"}).click();
    await p.waitForFunction(()=>document.documentElement.lang==="zh-CN");
    assert.equal(await p.locator("body").evaluate(e=>getComputedStyle(e).backgroundColor),"rgb(242, 246, 244)");
    await p.evaluate(()=>localStorage.removeItem("linkhub-admin-theme"));
    await p.emulateMedia({colorScheme:"dark"});
    await p.goto(origin+"/wifi");
    assert.equal(await p.locator("body").evaluate(e=>getComputedStyle(e).backgroundColor),"rgb(17, 29, 24)");
    assert(await p.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    assert.deepEqual(errors,[]);
    console.log("PASS: English headings across all 11 routes, local language/theme persistence, mobile drawer controls, system dark, login errors, no overflow",JSON.stringify(leaves));
  }finally{await browser.close();}
})().catch(e=>{console.error(e);process.exitCode=1;});
