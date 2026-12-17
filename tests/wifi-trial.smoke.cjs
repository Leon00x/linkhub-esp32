const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const { chromium } = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");

let fail = true, posted = null, id = 0, polls = 0;
const sample = { ok:true, wifiList:[{ssid:"Fixture A",hasPassword:true},{ssid:"Fixture B",hasPassword:true}],connected:false,mode:"ap",ip:"192.168.4.1" };
const s = http.createServer(async (req,res) => {
  const url = new URL(req.url,"http://localhost");
  const files = { "/wifi":"wifi.html","/shared.css":"shared.css","/shared.js":"shared.js" };
  if (files[url.pathname]) {
    const name=files[url.pathname];
    res.writeHead(200,{"Content-Type":(name.endsWith(".css")?"text/css":name.endsWith(".js")?"application/javascript":"text/html")+";charset=utf-8"});
    return res.end(fs.readFileSync("data/"+name));
  }
  function json(d, code=200) {res.writeHead(code,{"Content-Type":"application/json"});res.end(JSON.stringify(d));}
  if (url.pathname==="/api/wifi" && req.method==="POST") {
    let body="";for await(const chunk of req)body+=chunk;
    posted=JSON.parse(body);id++;polls=0;
    return json({ok:true,trialId:id,state:"testing"},202);
  }
  if (url.pathname==="/api/wifi") return json(sample);
  if (url.pathname==="/api/wifi/scan") return json({ok:true,state:"done",networks:[{ssid:"Fixture C",secure:true,rssi:-52,channel:6}]});
  if (url.pathname==="/api/wifi/trial") {
    if (!id) return json({ok:true,state:"idle"});
    if (++polls<=1) return json({ok:true,trialId:id,state:"testing"});
    if (fail && posted.action === "verify") return json({ok:true,trialId:id,state:"failed",reason:202,message:"认证失败；原配置未改动"});
    return json({ok:true,trialId:id,state:{save:"saved",verify:"verified",switch:"switched"}[posted.action],ip:"192.0.2.5"});
  }
  return json({ok:false},404);
});
(async()=>{
  await new Promise(r=>s.listen(0,"127.0.0.1",r));
  let b;
  try {
    b=await chromium.launch({headless:true,
      ...(process.env.PLAYWRIGHT_CHANNEL?{channel:process.env.PLAYWRIGHT_CHANNEL}:{}),
      ...(process.env.LINKHUB_BROWSER_EXECUTABLE?{executablePath:process.env.LINKHUB_BROWSER_EXECUTABLE}:{}),
      args:["--no-sandbox"]});
    const page=await b.newPage({viewport:{width:390,height:840}});
    const errs=[];page.on("pageerror",e=>errs.push(String(e)));
    await page.goto("http://127.0.0.1:"+s.address().port+"/wifi");
    await page.locator("#wifiEntry1").waitFor();
    const entry=page.locator("#wifiEntry1");
    assert.equal(await page.locator('input[type="password"]').count(),0);
    await entry.getByRole("button",{name:"编辑密码",exact:true}).click();
    assert.equal(await entry.locator("input").inputValue(),"");
    await entry.locator("input").fill("fixture-incorrect");
    await entry.getByRole("button",{name:"验证密码",exact:true}).click();
    await page.getByText(/原因码 202/).waitFor();
    assert.equal(posted.action,"verify");
    assert.equal(posted.targetSsid,"Fixture B");
    assert.equal(await entry.locator("input").inputValue(),"fixture-incorrect");
    assert.equal(await page.locator("#configFields").isDisabled(),false);
    fail=false;
    await entry.locator("input").fill("fixture-correct");
    await entry.getByRole("button",{name:"验证密码",exact:true}).click();
    await page.getByText(/密码验证成功/).waitFor();
    assert.equal(posted.action,"verify");
    assert.equal(await entry.locator("input").inputValue(),"fixture-correct");
    await page.locator("#saveAllBtn").click();
    await page.getByText(/配置已保存，未切换当前连接/).waitFor();
    assert.equal(posted.action,"save");
    assert.equal("targetSsid" in posted,false);
    assert.equal(await page.locator('input[type="password"]').count(),0);
    sample.mode="sta"; sample.connected=true; sample.currentSsid="Fixture A";
    await page.reload();
    await entry.getByRole("button",{name:"编辑密码",exact:true}).waitFor();
    assert.equal(await page.getByRole("button",{name:"验证密码",exact:true}).count(),0);
    await page.getByRole("button",{name:/Fixture C/}).click();
    await page.locator("#newWifiPass").fill("fixture-new");
    await page.locator("#connectWifiBtn").click();
    await page.locator("#newWifiPass").waitFor({state:"detached"});
    assert.equal(posted.action,"save");
    assert.equal("targetSsid" in posted,false);
    assert.equal(posted.wifiList.at(-1).ssid,"Fixture C");
    const before=id;
    page.once("dialog",d=>d.dismiss());
    await entry.getByRole("button",{name:"切换到此网络",exact:true}).click();
    assert.equal(id,before);
    page.once("dialog",d=>d.accept());
    await entry.getByRole("button",{name:"切换到此网络",exact:true}).click();
    await page.getByText(/新地址：http:\/\/192\.0\.2\.5/).waitFor();
    assert.equal(posted.action,"switch");
    assert.equal(posted.targetSsid,"Fixture B");
    assert.deepEqual(posted.wifiList.map(x=>x.ssid),["Fixture A","Fixture B"]);
    const dims=await page.evaluate(()=>[document.documentElement.scrollWidth,innerWidth]);
    assert(dims[0]<=dims[1]+1);
    await page.setViewportSize({width:1280,height:840});
    const layout = await page.locator(".grid-2 > *").evaluateAll(els=>els.map(e=>Math.round(e.getBoundingClientRect().left)));
    assert(layout[0]<layout[1]);
    assert.match(await page.locator(".grid-2 > :first-child h2").innerText(),/已保存/);
    assert.deepEqual(errs,[]);
    console.log("PASS: hidden credentials; AP-only verification and failure; save-only; confirmed switch; desktop/mobile");
  } finally { if(b)await b.close();s.close(); }
})().catch(e=>{console.error(e);process.exitCode=1;});
