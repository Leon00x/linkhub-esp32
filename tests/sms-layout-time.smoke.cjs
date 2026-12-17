const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const { chromium } = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");

const first = {id:"T1", direction:"inbound", status:"received", address:"fixture", body:"example", truncated:true,
  storedAt:Date.parse("2026-12-17T15:47:00Z")/1000, timestamp:"26121700000032"};
const second = {id:"T2", direction:"inbound", status:"received", address:"fixture", body:"old fixture",
  storedAt:45, timestamp:"251217104500:0"};
const items = [first,second,...Array.from({length:14},(_,i)=>({...first,id:"M"+i,body:"X".repeat(160),truncated:false}))];
const server = http.createServer((req,res)=>{
  const url=new URL(req.url,"http://localhost");
  const file = {"/sms":"sms.html","/shared.css":"shared.css","/shared.js":"shared.js"}[url.pathname];
  if (file) {
    res.writeHead(200,{"Content-Type":{".css":"text/css",".js":"application/javascript",".html":"text/html"}[file.slice(file.lastIndexOf("."))]});
    return res.end(fs.readFileSync("data/"+file));
  }
  res.setHeader("Content-Type","application/json");
  if (url.pathname==="/api/sms/T1") return res.end(JSON.stringify({ok:true,data:{...first,body:"Z".repeat(1200),truncated:false}}));
  if (url.pathname==="/api/sms") {
    return res.end(JSON.stringify({ok:true,data:{
      messages:url.searchParams.has("cursor")?[{...second,id:"LAST"}]:items,
      nextCursor:url.searchParams.has("cursor")?null:"NEXT"
    }}));
  }
  res.writeHead(404);res.end(JSON.stringify({ok:false}));
});
(async()=>{
  await new Promise(r=>server.listen(0,"127.0.0.1",r));
  let browser;
  try {
    browser=await chromium.launch({headless:true,
      ...(process.env.LINKHUB_HEADLESS_CHROMIUM?{executablePath:process.env.LINKHUB_HEADLESS_CHROMIUM}:{}),
      args:["--no-sandbox"]});
    const url="http://127.0.0.1:"+server.address().port+"/sms";
    for(const width of [1360,390,320]){
      const page=await browser.newPage({viewport:{width,height:850},timezoneId:"Asia/Kuala_Lumpur"});
      const errors=[];page.on("pageerror",e=>errors.push(e.message));
      await page.goto(url);
      const one=page.locator('[data-id="T1"].msg'), two=page.locator('[data-id="T2"].msg');
      await one.waitFor();
      const fixtures=await page.evaluate(()=>{
        const now=new Date("2026-12-18T00:00:00+08:00");
        return [
          {direction:"inbound",storedAt:1797522420,timestamp:"25120000000032"},
          {direction:"inbound",storedAt:120,timestamp:"26121715470000"},
          {direction:"inbound",timestamp:"251217104500:0"},
          {direction:"inbound",timestamp:"2026-12-17T15:47:00.5Z"},
          {direction:"outbound",timestamp:"2026-12-17 23:47:00+0800",status:"accepted"},
          {direction:"outbound",timestamp:"2026-12-17T22:47:00+07:00",status:"failed"},
          {direction:"inbound",timestamp:"2026-02-30T10:00:00Z"},
          {direction:"inbound",timestamp:"261217154700=9"},
          {direction:"inbound",timestamp:"未知",storedAt:24},
          {direction:"inbound",storedAt:978307200000},
          {direction:"outbound",timestamp:"not a timestamp"}
        ].map(m=>window.SMSF.smsTime(m,now));
      });
      assert.equal(fixtures[0].label,"接收时间");
      assert.equal(fixtures[1].text,"12月17日 23:47");
      assert.deepEqual(fixtures[2],{label:"短信中心时间",text:"2025年12月17日 23:45",iso:"2025-12-17T15:45:00.000Z"});
      assert.equal(fixtures[3].text,"12月17日 23:47");
      assert.equal(fixtures[4].text,"12月17日 23:47");
      assert.equal(fixtures[4].label,"发送时间");
      assert.equal(fixtures[5].label,"发送尝试时间");
      for(const i of [6,7,8,10]) assert.equal(fixtures[i].text,"不可用");
      assert.match(fixtures[9].text,/^2001年/);
      assert.match(await one.locator(".msg-meta").innerText(),/接收时间：.*12月17日 23:47/);
      assert.doesNotMatch(await one.locator(".msg-meta").innerText(),/T15:47:00|261217/);
      assert.match(await two.locator(".msg-meta").innerText(),/短信中心时间：2025年12月17日 23:45/);
      const layout=await page.evaluate(()=>{
        const g=id=>document.querySelector(id).getBoundingClientRect();
        const t=g("#smsText"),p=g("#smsTo"),c=g("#compose"), l=g(".sms-history-scroll");
        const el=document.querySelector(".sms-history-scroll");
        return {composeBottom:c.bottom,historyTop:l.top,compact:t.left>p.right,
          resize:getComputedStyle(document.querySelector("#smsText")).resize,
          wraps:document.documentElement.scrollWidth<=innerWidth,
          overflow:el.scrollHeight>el.clientHeight,tab:el.tabIndex};
      });
      assert.ok(layout.historyTop>layout.composeBottom);
      assert.equal(layout.compact,width>951);
      assert.equal(layout.resize,"vertical");
      assert.ok(layout.wraps && layout.overflow && layout.tab===0);
      if(width>951){
        const b=await page.locator("#smsText").boundingBox();
        await page.mouse.move(b.x+b.width-4,b.y+b.height-4);
        await page.mouse.down(); await page.mouse.move(b.x+b.width-4,b.y+b.height+55,{steps:5});
        await page.mouse.up();
        assert.ok((await page.locator("#smsText").boundingBox()).height>b.height+20);
      }
      const initialHeight=(await page.locator("#smsText").boundingBox()).height;
      const resize=page.locator("#resizeSmsText");
      await resize.click();
      assert.equal(await resize.getAttribute("aria-expanded"),"true");
      assert.ok((await page.locator("#smsText").boundingBox()).height>initialHeight+35);
      await page.getByRole("button",{name:"恢复输入框"}).click();
      assert.equal(await resize.getAttribute("aria-expanded"),"false");
      await one.getByRole("button",{name:"查看全文"}).click();
      await one.locator(".msg-body").getByText("Z".repeat(1200)).waitFor();
      assert.match(await one.locator(".msg-meta").innerText(),/接收时间/);
      assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
      await page.getByRole("button",{name:"加载更多"}).click();
      await page.locator('[data-id="LAST"].msg').waitFor();
      assert.deepEqual(errors,[]);
      await page.close();
    }
    console.log("PASS: SMS time/source, ISO and signed-PDU, desktop/mobile layout, drag resize, detail and pagination");
  } finally {if(browser) await browser.close();server.close();}
})().catch(e=>{console.error(e);process.exitCode=1;});
