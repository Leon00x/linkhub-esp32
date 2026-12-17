const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const {chromium} = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");

const privateFixture = "synthetic-provider-payload-not-for-ui";
const cfg = {ok:true,pushRevision:1,pushCount:4,pushStrategy:0,pushChannels:[
  {enabled:true,type:2,name:"Bark fixture",url:"https://api.day.app/push",hasBarkDeviceKey:true,barkTtl:600},
  {enabled:true,type:1,name:"Webhook fixture",url:"https://fixture.invalid"},
  {enabled:true,type:12,name:"SMS fixture",url:"+12025550102"},
  {enabled:false,type:2,name:"Paused fixture",url:"https://api.day.app/push"}
]};
const files={"/push":"push.html","/shared.js":"shared.js","/shared.css":"shared.css"};
const posts=[];
let fail=false, noReply=false, skipPoll=false, polls=0, saves=0;
const server=http.createServer(async (req,res)=>{
  const url=new URL(req.url,"http://localhost");
  const f=files[url.pathname];
  if(f){
    res.writeHead(200,{"Content-Type":(f.endsWith(".css")?"text/css":f.endsWith(".js")?"application/javascript":"text/html")+";charset=utf-8"});
    return res.end(fs.readFileSync("data/"+f));
  }
  const json=(data,status=200)=>{res.writeHead(status,{"Content-Type":"application/json"});return res.end(JSON.stringify(data));};
  if(url.pathname==="/api/config/detail")return json(cfg);
  if(url.pathname==="/api/save"){
    for await(const _ of req){ /* Synthetic fixture does not persist user data. */ }
    saves++;
    return json({ok:true});
  }
  if(url.pathname==="/api/push/test" && req.method==="POST"){
    let body="";for await(const chunk of req)body+=chunk;
    posts.push(JSON.parse(body));polls=0;
    assert.equal(req.headers["x-linkhub-request"],"1");
    if(noReply)return;
    return json({ok:true,id:posts.length,state:"queued"},202);
  }
  if(url.pathname==="/api/push/test"){
    assert.equal(url.searchParams.get("id"),String(posts.length));
    if(skipPoll && polls++===0) return json({ok:false},503);
    const state=++polls<2?"running":fail?"failed":"accepted";
    return json({ok:true,id:posts.length,state,message:privateFixture});
  }
  return json({ok:false},404);
});

(async()=>{
  await new Promise(resolve=>server.listen(0,"127.0.0.1",resolve));
  let browser;
  try{
    const shell=process.env.LINKHUB_HEADLESS_SHELL;
    if(shell)assert(shell.endsWith("/chrome-headless-shell"),"Use the isolated Chromium headless shell");
    browser=await chromium.launch({headless:true,...(shell?{executablePath:shell}:{})});
    const p=await browser.newPage({viewport:{width:390,height:850}});
    await p.addInitScript(()=>{
      const original=window.setTimeout;
      window.setTimeout=(cb,ms,...args)=>original(cb,ms===800?45:(ms===8000?160:ms),...args);
    });
    const errors=[];p.on("pageerror",e=>errors.push(e.message));
    const select=label=>p.locator("#channelPicker").getByText(label,{exact:false}).click();
    await p.goto("http://127.0.0.1:"+server.address().port+"/push");
    const btn=p.getByRole("button",{name:"发送测试通知",exact:true});
    await btn.waitFor();
    assert.equal(await p.locator("#barkDeviceKey").inputValue(),"");
    await p.locator("#barkAdvanced summary").click();
    await p.locator("#barkGroup").fill("fixture-unsaved");
    assert.equal(await btn.isDisabled(),true);
    await p.getByText("请先保存推送配置，再发送测试。",{exact:true}).waitFor();
    assert.equal(posts.length,0);
    await p.locator("#saveBtn").click();
    await p.getByText("推送配置已保存",{exact:true}).waitFor();
    assert.equal(saves,1);
    skipPoll=true;
    await btn.click();
    await p.getByText(/是否收到，请以手机或接收端为准/).waitFor();
    assert.deepEqual(posts,[{index:0,revision:1}]);
    assert.equal(await p.getByText(privateFixture).count(),0);
    await select("Webhook fixture");
    await p.locator("#testResult").waitFor({state:"hidden"});
    fail=true;
    await btn.click();
    await p.getByText(/测试失败，服务未确认受理/).waitFor();
    assert.deepEqual(posts,[{index:0,revision:1},{index:1,revision:1}]);
    await select("SMS fixture");
    await btn.waitFor({state:"hidden"});
    await p.getByText(/避免产生短信费用/).waitFor();
    await select("Paused fixture");
    assert.equal(await btn.isDisabled(),true);
    await select("Bark fixture");
    noReply=true;
    await btn.click();
    await p.getByText(/未确认测试结果，可能已发送/).waitFor();
    p.once("dialog",d=>d.dismiss());
    await btn.click();
    assert.equal(posts.length,3,"ambiguous outcome must not automatically resend");
    assert(await p.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    assert.deepEqual(errors,[]);
    console.log("PASS: per-channel saved-only test, Bark/Webhook result, no provider error leak, no SMS or automatic resend");
  }finally{if(browser)await browser.close();server.close();}
})().catch(e=>{console.error(e);process.exitCode=1;});
