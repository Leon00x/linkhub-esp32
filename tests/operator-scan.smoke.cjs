const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const { chromium } = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");
let state = "idle", starts = 0, flightQueries = 0, polls = 0, denyPolls = false, hangPolls = false;
const fixture = {code:"50212", name:"Fixture carrier", status:2, available:true, act:7};
const server = http.createServer((req,res) => {
  const u = new URL(req.url,"http://localhost");
  const files = {"/mobile":"mobile.html","/shared.js":"shared.js","/shared.css":"shared.css"};
  if (files[u.pathname]) {
    const f = files[u.pathname];
    res.writeHead(200,{"Content-Type":(f.endsWith(".css")?"text/css":f.endsWith(".js")?"application/javascript":"text/html")+";charset=utf-8"});
    return res.end(fs.readFileSync("data/"+f));
  }
  const json = (data,status=200) => {
    res.writeHead(status,{"Content-Type":"application/json"});
    return res.end(JSON.stringify(data));
  };
  if (u.pathname === "/api/mobile") {
    return json({ok:true,autoSelect:false,ready:true,carrier:"Current fixture",signal:"-80 dBm",scanRunning:state==="running"});
  }
  if (u.pathname === "/flight") {
    flightQueries++;
    assert.notEqual(state,"running","must not queue modem query behind a scan");
    return json({ok:true,message:"<table><tr><td>CFUN</td><td>1</td></tr></table>"});
  }
  if (u.pathname === "/api/mobile/operators") {
    const start = u.searchParams.get("start") === "1";
    if (start) { starts++; state = "running"; }
    else if (state==="running") polls++;
    if (hangPolls && !start) return; // Client timeout must release its stalled request.
    if (denyPolls && !start) return json({ok:false},503);
    return json({ok:true,state,elapsedMs:Math.min(polls,100)*1000,timeoutMs:180000,
      operators:state==="done"?[fixture]:[],error:state==="error"?"模组未返回扫描结果":""}, start?202:200);
  }
  return json({ok:false},404);
});
(async () => {
  await new Promise(resolve=>server.listen(0,"127.0.0.1",resolve));
  let browser;
  try {
    browser = await chromium.launch({headless:true,
      ...(process.env.PLAYWRIGHT_CHANNEL?{channel:process.env.PLAYWRIGHT_CHANNEL}:{}),
      ...(process.env.LINKHUB_BROWSER_EXECUTABLE?{executablePath:process.env.LINKHUB_BROWSER_EXECUTABLE}:{}),
      args:["--no-sandbox"]});
    const page = await browser.newPage({viewport:{width:390,height:810}});
    await page.addInitScript(()=>{
      const original=window.setTimeout;
      window.setTimeout=(cb, ms, ...args)=>original(cb, ms===1500?30:(ms===8000?120:ms), ...args);
    });
    const problems=[];page.on("pageerror",e=>problems.push(e.message));
    const url="http://127.0.0.1:"+server.address().port+"/mobile";
    await page.goto(url);
    await page.locator("#scanBtn").click();
    await page.waitForFunction(()=>document.querySelector("#scanStatus").textContent.includes("已等待"));
    assert.equal(starts,1);
    assert.equal(await page.locator("#refreshBtn").isDisabled(),true);
    assert.equal(await page.locator("#applyBtn").isDisabled(),true);
    await page.reload();
    await page.getByText(/扫描期间暂不查询飞行模式/).waitFor();
    assert.equal(flightQueries,1);
    assert.equal(await page.locator("#scanBtn").isDisabled(),true);
    denyPolls=true;
    await page.getByText(/暂时读不到扫描状态/).waitFor();
    denyPolls=false;
    await page.getByRole("button",{name:"查询扫描结果"}).click();
    await page.getByText(/正在扫描运营商 · 已等待/).waitFor();
    assert.equal(starts,1,"retry must only read status");
    state="done";
    await page.getByText("Fixture carrier",{exact:true}).waitFor();
    await page.getByText(/扫描完成，共发现 1 个运营商/).waitFor();
    await page.getByRole("button",{name:"开启飞行模式",exact:true}).waitFor();
    await page.locator("#scanBtn").click();
    await page.getByText(/正在扫描运营商 · 已等待/).waitFor();
    assert.equal(starts,2,"next scan should be possible after completion");
    hangPolls=true;
    await page.getByText(/暂时读不到扫描状态/).waitFor();
    hangPolls=false;
    state="error";
    await page.getByRole("button",{name:"查询扫描结果"}).click();
    await page.getByText("模组未返回扫描结果",{exact:true}).waitFor();
    await page.waitForFunction(()=>!document.querySelector("#scanBtn").disabled);
    assert.equal(starts,2);
    assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    assert.deepEqual(problems,[]);
    console.log("PASS: operator scan stays responsive, resumes after reload, recovers status errors, completes and repeats");
  } finally { if (browser) await browser.close(); server.close(); }
})().catch(e=>{console.error(e);process.exitCode=1});
