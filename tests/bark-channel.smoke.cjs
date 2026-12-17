const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const {chromium} = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");
const official="https://api.day.app/push";
const channelsSource=fs.readFileSync("src/push/push_channels.cpp","utf8");
assert.match(channelsSource,/if\s*\(ch\.barkTtl\)\s*doc\["ttl"\]\s*=\s*ch\.barkTtl/);
assert.match(channelsSource,/case PUSH_TYPE_BARK:\s*return sendBark\(saved, sender, plain, timestamp\)/);
const secrets=["fake-secret-A","fake-secret-B","fake-secret-new","fake-secret-copy"];
let rows=[
  {enabled:true,type:2,name:"Phone A",url:official,secret:secrets[0],barkGroup:"work",barkTtl:40,key1:"A title"},
  {enabled:true,type:2,name:"Phone B",url:official,secret:secrets[1],barkGroup:"personal",barkTtl:80,key1:"B title"},
  {enabled:true,type:2,name:"No key",url:official,secret:""},
  {enabled:false,type:2,name:"Disabled",url:official,secret:""}
];
let revision=10, saves=0, jobs=0;
const sent=[];
const files={"/push":"push.html","/shared.js":"shared.js","/shared.css":"shared.css"};
const server=http.createServer(async(req,res)=>{
  const url=new URL(req.url,"http://localhost");
  const f=files[url.pathname];
  if(f){
    res.writeHead(200,{"Content-Type":(f.endsWith(".css")?"text/css":f.endsWith(".js")?"application/javascript":"text/html")+";charset=utf-8"});
    return res.end(fs.readFileSync("data/"+f));
  }
  const json=(d,status=200)=>{res.writeHead(status,{"Content-Type":"application/json"});res.end(JSON.stringify(d));};
  if(url.pathname==="/api/config/detail"){
    const publicRows=rows.map(({secret,...r})=>({...r,hasBarkDeviceKey:!!secret}));
    assert(!secrets.some(s=>JSON.stringify(publicRows).includes(s)));
    return json({ok:true,pushRevision:revision,pushCount:rows.length,pushStrategy:0,pushChannels:publicRows});
  }
  if(url.pathname==="/api/save"){
    const parts=[];for await(const c of req)parts.push(c);
    const values=await new Response(Buffer.concat(parts),{headers:{"Content-Type":req.headers["content-type"]}}).formData();
    if(Number(values.get("pushRevision"))!==revision)return json({ok:false,error:"stale_config"},409);
    assert.equal(values.has("barkDeviceKey"),false);
    rows=Array.from({length:Number(values.get("pushCount"))},(_,i)=>{
      const p="push"+i;
      const old=values.get(p+"oldIndex");
      return {enabled:values.has(p+"en"),type:Number(values.get(p+"type")),name:values.get(p+"name"),
        url:values.get(p+"url"),key1:values.get(p+"key1"),barkGroup:values.get(p+"barkGroup"),barkTtl:Number(values.get(p+"barkTtl")),
        secret:values.get(p+"barkDeviceKey")||(old!==null?rows[Number(old)].secret:"")};
    });
    saves++;revision++;
    return json({ok:true});
  }
  if(url.pathname==="/api/push/test"&&req.method==="POST"){
    const bytes=[];for await(const c of req)bytes.push(c);
    const d=JSON.parse(Buffer.concat(bytes));
    assert.deepEqual(Object.keys(d).sort(),["index","revision"]);
    if(d.revision!==revision)return json({ok:false,error:"stale_config"},409);
    assert(rows[d.index]?.enabled && rows[d.index]?.secret);
    sent.push({name:rows[d.index].name,secret:rows[d.index].secret,ttl:rows[d.index].barkTtl});
    return json({ok:true,id:++jobs,state:"queued"},202);
  }
  if(url.pathname==="/api/push/test")return json({ok:true,id:jobs,state:"accepted"});
  return json({ok:false},404);
});
(async()=>{
  await new Promise(r=>server.listen(0,"127.0.0.1",r));
  let browser;
  try{
    const shell=process.env.LINKHUB_HEADLESS_SHELL;
    if(shell)assert(shell.endsWith("/chrome-headless-shell"),"Use the isolated Chromium headless shell");
    browser=await chromium.launch({headless:true,...(shell?{executablePath:shell}:{})});
    const p=await browser.newPage({viewport:{width:390,height:850}});
    const errors=[];p.on("pageerror",e=>errors.push(e.message));
    p.on("dialog",d=>d.accept());
    p.on("response",async r=>{
      if(r.url().includes("/api/config/detail")){
        const b=await r.text();
        assert(!secrets.some(s=>b.includes(s)));
      }
    });
    await p.goto("http://127.0.0.1:"+server.address().port+"/push");
    const select=name=>p.locator("#channelPicker").locator("b").filter({hasText:new RegExp("^\\d+\\. "+name+"$")}).click();
    const key=p.locator("#barkDeviceKey");
    const test=p.locator("#testChannel");
    await key.waitFor();
    assert.equal(await key.inputValue(),"");
    assert.equal(await key.getAttribute("type"),"password");
    assert.equal(await p.locator("#barkAdvanced").getAttribute("open"),null);
    await p.locator("#barkAdvanced summary").click();
    assert.equal(await p.locator("#barkGroup").inputValue(),"work");
    await test.click();
    await p.getByText(/推送接口已受理测试/).waitFor();
    await select("Phone B");
    assert.equal(await key.inputValue(),"");
    await p.locator("#barkAdvanced summary").click();
    assert.equal(await p.locator("#barkGroup").inputValue(),"personal");
    await test.click();
    await p.getByText(/推送接口已受理测试/).waitFor();
    assert.deepEqual(sent.map(x=>x.secret),secrets.slice(0,2));
    assert.deepEqual(sent.map(x=>x.ttl),[40,80]);
    await select("No key");
    assert.equal(await test.isDisabled(),true);
    await p.getByText("此通道没有已保存的 Bark 密钥。",{exact:true}).waitFor();
    await p.locator("#editEnabled").uncheck();
    await select("Disabled");
    assert.equal(await test.isDisabled(),true);
    await select("Phone B");
    await p.locator("#duplicateBark").click();
    assert.equal(await key.inputValue(),"");
    assert.equal(await p.locator("#editEnabled").isChecked(),false);
    await p.locator("#editEnabled").check();
    await p.locator("#saveBtn").click();
    await p.getByText(/已启用，请补全必填配置/).waitFor();
    assert.equal(saves,0);
    await key.fill(secrets[3]);
    await p.locator("#saveBtn").click();
    await p.getByText("推送配置已保存",{exact:true}).waitFor();
    assert.equal(await key.inputValue(),"");
    assert.deepEqual(rows.map(x=>x.secret),[secrets[0],secrets[1],"","",secrets[3]]);
    assert.equal(rows[4].barkTtl,0,"new copy must not inherit automatic expiration");
    assert.deepEqual(rows.slice(0,2).map(x=>x.barkTtl),[40,80]);
    await p.locator("#addPushBtn").click();
    assert.equal(await key.inputValue(),"");
    await p.locator("#barkAdvanced summary").click();
    const ttl=p.locator("#barkTtl");
    assert.equal(await ttl.inputValue(),"");
    assert.match(await ttl.getAttribute("placeholder"),/不过期/);
    await p.locator("#editName").fill("New phone");
    await p.locator("#editEnabled").check();
    await key.fill(secrets[2]);
    await p.locator("#saveBtn").click();
    await p.getByText("推送配置已保存",{exact:true}).waitFor();
    assert.equal(await key.inputValue(),"");
    assert.equal(rows.at(-1).secret,secrets[2]);
    assert.equal(rows.at(-1).barkTtl,0,"new channel defaults to no TTL");
    await test.click();
    await p.getByText(/推送接口已受理测试/).waitFor();
    assert.equal(sent.at(-1).ttl,0);
    await select("Phone B");
    await p.locator("#barkAdvanced summary").click();
    assert.equal(await ttl.inputValue(),"80");
    await ttl.fill("");
    await p.locator("#saveBtn").click();
    await p.getByText("推送配置已保存",{exact:true}).waitFor();
    assert.deepEqual(rows.slice(0,2).map(x=>x.barkTtl),[40,0],"clearing only changes selected channel");
    await select("Phone A");
    await p.locator("#removeChannel").click();
    await p.locator("#saveBtn").click();
    await p.getByText("推送配置已保存",{exact:true}).waitFor();
    assert.equal(rows[0].name,"Phone B");
    assert.equal(rows[0].secret,secrets[1]);
    const html=await p.content();
    assert(!secrets.some(s=>html.includes(s)));
    revision++; // Simulate another management client saving after this page loaded.
    await test.click();
    await p.getByText(/配置已变化/).waitFor();
    assert.equal(sent.length,3);
    assert.equal(await test.isDisabled(),true);
    assert(await p.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    assert.deepEqual(errors,[]);
    console.log("PASS: independent Bark targets, hidden keys, duplicate/add/delete identity, no default TTL and preserved explicit TTL, and stale-revision rejection");
  }finally{if(browser)await browser.close();server.close();}
})().catch(e=>{console.error(e);process.exitCode=1;});
