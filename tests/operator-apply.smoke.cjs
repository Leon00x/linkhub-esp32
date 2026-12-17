const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const {chromium} = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");
const files = {"/mobile":"mobile.html","/shared.js":"shared.js","/shared.css":"shared.css"};
let jobs=0, posts=0, flight=0, pending=null, saved="50219", hangSubmit=false;
const server=http.createServer(async (req,res)=>{
  const url=new URL(req.url,"http://localhost");
  const f=files[url.pathname];
  if(f){res.writeHead(200,{"Content-Type":(f.endsWith(".css")?"text/css":f.endsWith(".js")?"application/javascript":"text/html")+";charset=utf-8"});return res.end(fs.readFileSync("data/"+f));}
  const json=(x,status=200)=>{res.writeHead(status,{"Content-Type":"application/json"});return res.end(JSON.stringify(x));};
  if(url.pathname==="/api/mobile" && req.method==="POST"){
    posts++;
    if(hangSubmit) return; // No response and no new status identity; client must not retry POST.
    const chunks=[];for await(const c of req)chunks.push(c);
    const data=JSON.parse(Buffer.concat(chunks));
    pending={id:++jobs,mode:data.mode,targetOperator:data.operator,state:"applying",busy:true};
    assert.equal(req.headers["x-linkhub-request"],"1");
    return json({ok:true,operationId:jobs,apply:pending},202);
  }
  if(url.pathname==="/api/mobile"){
    if(pending?.busy)assert.equal(url.searchParams.has("refresh"),false);
    return json({ok:true,ready:true,carrier:saved==="50212"?"Maxis":"CelcomDigi",operatorCode:saved,
      autoSelect:false,lockedOperator:saved,lockedOperatorName:saved==="50212"?"Maxis":"CelcomDigi",
      apply:pending || {id:0,state:"idle",busy:false}});
  }
  if(url.pathname==="/api/mobile/operators")return json({ok:true,state:"done",operators:[
    {code:"50212",name:"Maxis",act:7,status:1,available:true},{code:"50219",name:"CelcomDigi",act:7,status:2,available:true}]});
  if(url.pathname==="/flight"){
    assert(!pending?.busy);
    flight++;
    return json({ok:true,message:"<table><tr><td>CFUN</td><td>1</td></tr></table>"});
  }
  return json({ok:false},404);
});
(async()=>{
  await new Promise(r=>server.listen(0,"127.0.0.1",r));
  let browser;
  try {
    // Use bundled headless Chromium only. Do not select the user's installed browser.
    const shell=process.env.LINKHUB_HEADLESS_SHELL;
    if(shell)assert(shell.endsWith("/chrome-headless-shell"), "Use the isolated Chromium headless shell");
    browser=await chromium.launch({headless:true,...(shell?{executablePath:shell}:{})});
    const page=await browser.newPage({viewport:{width:390,height:850}});
    await page.addInitScript(()=>{
      const original=window.setTimeout;
      window.setTimeout=(cb,ms,...args)=>original(cb,ms===1500?35:(ms===8000?135:ms),...args);
    });
    const errors=[];page.on("pageerror",e=>errors.push(e.message));
    const path="http://127.0.0.1:"+server.address().port+"/mobile";
    await page.goto(path);
    await page.getByRole("button",{name:/Maxis/}).click();
    await page.locator("#applyBtn").click();
    await page.getByText(/尚未收到模组确认/).waitFor();
    assert.equal(posts,1);assert.equal(pending.targetOperator,"50212");
    assert.equal(await page.locator("#scanBtn").isDisabled(),true);
    assert.equal(await page.locator("#flightToggleBtn").isDisabled(),true);
    assert.equal(await page.locator("#statCarrier").innerText(),"CelcomDigi");
    pending={...pending,state:"registering",commandAccepted:true};
    await page.reload();
    await page.getByText(/新配置尚未保存/).waitFor();
    assert.equal(flight,1,"no synchronous query while the modem is busy");
    assert.equal(await page.locator("#statCarrier").innerText(),"CelcomDigi");
    pending={...pending,state:"unverified",busy:false};
    await page.getByText(/保留原保存配置/).waitFor();
    assert.equal(posts,1);
    page.on("dialog",d=>d.accept());
    await page.getByRole("button",{name:/Maxis/}).click();
    await page.locator("#applyBtn").click();
    await page.getByText(/尚未收到模组确认/).waitFor();
    pending={...pending,state:"registered",saved:true,observedOperator:"50212",roaming:true,busy:false};
    saved="50212";
    await page.getByText(/已确认 LTE 漫游注册 · PLMN 50212/).waitFor();
    assert.equal(await page.locator("#statCarrier").innerText(),"Maxis");
    await page.locator('input[value="auto"]').check();
    await page.locator("#applyBtn").click();
    await page.getByText(/尚未收到模组确认/).waitFor();
    assert.equal(pending.mode,"auto");
    pending={...pending,busy:false,state:"failed",message:"模组拒绝选网命令"};
    await page.getByText("模组拒绝选网命令",{exact:true}).waitFor();
    assert.equal(await page.locator("#statCarrier").innerText(),"Maxis");
    hangSubmit=true;
    await page.locator("#applyBtn").click();
    await page.getByText(/未找到可确认的选网任务/).waitFor();
    assert.equal(posts,4);
    assert.deepEqual(errors,[]);
    console.log("PASS: pending/registration/reload, match/roaming, registration timeout, rejected auto, missing POST response and no duplicate write");
  }finally{if(browser)await browser.close();server.close();}
})().catch(e=>{console.error(e);process.exitCode=1;});
