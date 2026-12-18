const assert = require("node:assert/strict");
const fs = require("node:fs");
const { chromium } = require(process.env.PLAYWRIGHT_PACKAGE || "playwright");

const origin = "https://preview.linkhub.invalid";
const prefix = "/nested-preview/";
const moduleUrl = "https://unpkg.com/esp-web-tools@10.1.0/dist/web/install-button.js?module";
const paths = {
  "": ["site/index.html", "text/html"],
  "style.css": ["site/style.css", "text/css"],
  "install.js": ["site/install.js", "application/javascript"],
  "images/linkhub-logo.png": ["site/images/linkhub-logo.png", "image/png"],
  "images/overview.png": ["docs/images/overview.png", "image/png"],
  "images/sms.png": ["docs/images/sms.png", "image/png"]
};
const parts = [
 ["bootloader.bin", 0], ["partitions.bin", 0x8000], ["firmware.bin", 0x10000],
 ["userdata-empty.bin", 0x2e0000], ["littlefs.bin", 0x3b0000]
];
(async()=>{
  const shell=process.env.LINKHUB_HEADLESS_SHELL;
  if(shell) assert(shell.endsWith("/chrome-headless-shell"),"Use only the isolated Chromium headless shell");
  const browser=await chromium.launch({headless:true,...(shell?{executablePath:shell}:{})});
  const open = async ({mobile=false, invalid=false, unsupported=false, insecure=false, missingPart=false, sourceOnly=false}={})=>{
    const seen=[];
    const unexpected=[];
    const page=await browser.newPage({viewport:mobile?{width:390,height:844}:{width:1280,height:800}});
    await page.addInitScript(({unsupported,insecure})=>{
      if(insecure)Object.defineProperty(window,"isSecureContext",{value:false});
      if(unsupported) {
        delete Navigator.prototype.serial;
        delete navigator.serial;
      } else Object.defineProperty(navigator,"serial",{value:{requestPort(){
        window.fixturePickerCalls=(window.fixturePickerCalls||0)+1;
        return new Promise(()=>{});
      }}});
    },{unsupported,insecure});
    await page.route("**/*", async route=>{
      const url=new URL(route.request().url());
      if(url.href===moduleUrl){
        seen.push("module");
        return route.fulfill({contentType:"application/javascript",body:`
          customElements.define('esp-web-install-button',class extends HTMLElement {
            connectedCallback(){
              this.addEventListener('click',event=>{
                if(event.target.slot==='activate')navigator.serial.requestPort();
              });
            }
          });`});
      }
      if(url.origin!==origin || !url.pathname.startsWith(prefix)){
        unexpected.push(url.href);
        return route.abort();
      }
      const file=url.pathname.slice(prefix.length);
      if(paths[file]){
        return route.fulfill({contentType:paths[file][1],body:fs.readFileSync(paths[file][0])});
      }
      if(file==="firmware/manifest.json"){
        seen.push("manifest");
        if (sourceOnly) return route.fulfill({status:404});
        return route.fulfill({json:{name:"LinkHub",version:"1.2.3-test",new_install_prompt_erase:false,
          builds:[{chipFamily:invalid?"ESP32-S3":"ESP32-C3",
            parts:parts.map(([f,offset])=>({path:"1.2.3-test/parts/"+f,offset}))}]}});
      }
      if(file==="firmware/LinkHub-ESP32C3-ML307C-review.zip"){
        assert.equal(route.request().method(),"HEAD");
        return route.fulfill({status:sourceOnly?404:200,contentType:"application/zip",body:""});
      }
      if(parts.some(([f])=>file==="firmware/1.2.3-test/parts/"+f)){
        assert.equal(route.request().method(),"HEAD","world download only after click");
        return route.fulfill({status:missingPart&&file.endsWith("/littlefs.bin")?404:200,contentType:"application/octet-stream",body:""});
      }
      unexpected.push(file);
      return route.abort();
    });
    await page.goto(origin+prefix);
    assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),"horizontal overflow");
    return {page,seen,unexpected};
  };
  try{
    const desktop=await open();
    await desktop.page.getByText(/ESP32-C3 安装固件可用/).waitFor();
    assert.equal(await desktop.page.locator("#serialButton").isVisible(),false);
    assert.equal(await desktop.page.getByRole("link",{name:"LinkHub 首页"}).count(),1);
    assert.equal(await desktop.page.locator(".brand-mark").evaluate(img=>img.naturalWidth),96);
    assert.equal(await desktop.page.locator('link[rel="icon"]').getAttribute("href"),"./images/linkhub-logo.png");
    assert.doesNotMatch(await desktop.page.locator("body").innerText(), /Bark|Device Key|API Key/i);
    assert.equal(await desktop.page.evaluate(()=>window.fixturePickerCalls||0),0);
    assert.deepEqual(desktop.seen,["manifest"]);
    await desktop.page.locator("#downloadBundle").waitFor({state:"visible"});
    await desktop.page.locator("#installConsent").check();
    await desktop.page.locator("#serialButton").waitFor();
    assert.equal(await desktop.page.evaluate(()=>window.fixturePickerCalls||0),0);
    await desktop.page.locator("#serialButton").click();
    assert.equal(await desktop.page.evaluate(()=>window.fixturePickerCalls),1);
    await desktop.page.locator("#installConsent").uncheck();
    assert.equal(await desktop.page.locator("#serialButton").isVisible(),false);
    assert.equal(await desktop.page.getByRole("link",{name:"LinkHub 首页"}).count(),1);
    assert.equal(await desktop.page.locator(".brand-mark").evaluate(img=>img.naturalWidth),96);
    assert.equal(await desktop.page.locator('link[rel="icon"]').getAttribute("href"),"./images/linkhub-logo.png");
    assert.doesNotMatch(await desktop.page.locator("body").innerText(), /Bark|Device Key|API Key/i);
    assert.deepEqual(desktop.unexpected,[]);
    const english=await open();
    await english.page.getByRole("button",{name:"Switch to English"}).focus();
    await english.page.keyboard.press("Enter");
    assert.equal(await english.page.locator("html").getAttribute("lang"),"en");
    await english.page.getByRole("heading",{name:"Open-source SMS gateway",exact:true}).waitFor();
    await english.page.getByText(/A first-time installation erases existing data/).waitFor();
    await english.page.getByText(/ESP32-C3 installation firmware available/).waitFor();
    await english.page.getByRole("button",{name:"Dark mode",exact:true}).click();
    assert.equal(await english.page.getByRole("button",{name:"Dark mode",exact:true}).getAttribute("aria-pressed"),"true");
    assert.equal(await english.page.locator("body").evaluate(el=>getComputedStyle(el).backgroundColor),"rgb(17, 27, 30)");
    assert.equal(await english.page.locator("#installConsent").isChecked(),false);
    await english.page.locator("#installConsent").check();
    await english.page.getByText(/Ready. Click Web installer/).waitFor();
    assert.equal(await english.page.evaluate(()=>window.fixturePickerCalls||0),0);
    await english.page.getByRole("button",{name:"Web installer",exact:true}).click();
    assert.equal(await english.page.evaluate(()=>window.fixturePickerCalls),1);
    await english.page.reload();
    await english.page.getByText(/ESP32-C3 installation firmware available/).waitFor();
    assert.equal(await english.page.locator("html").getAttribute("lang"),"en");
    assert.equal(await english.page.locator("html").getAttribute("data-theme"),"dark");
    assert.equal(await english.page.locator("#installConsent").isChecked(),false);
    assert.equal(await english.page.locator("#serialButton").isVisible(),false);
    const source=await open({sourceOnly:true});
    await source.page.getByText(/本站尚未提供安装固件/).waitFor();
    assert.equal(await source.page.locator("#installConsent").isDisabled(),true);
    assert.equal(await source.page.locator("#downloadBundle").isVisible(),false);
    assert.deepEqual(source.seen,["manifest"]);
    const mobile=await open({mobile:true,unsupported:true});
    await mobile.page.getByText(/当前浏览器不支持 Web Serial/).waitFor();
    assert.equal(await mobile.page.locator("#installConsent").isDisabled(),true);
    assert.deepEqual(mobile.seen,[]);
    await mobile.page.emulateMedia({colorScheme:"dark"});
    await mobile.page.waitForFunction(()=>document.documentElement.dataset.appearance==="dark");
    await mobile.page.getByRole("button",{name:"Switch to English"}).click();
    await mobile.page.getByText(/This browser does not support Web Serial/).waitFor();
    await mobile.page.getByRole("button",{name:"Dark mode",exact:true}).click();
    assert.equal(await mobile.page.locator("html").getAttribute("data-theme"),"light");
    assert(await mobile.page.evaluate(()=>document.documentElement.scrollWidth===innerWidth),"English mobile control overflow");

    const insecure=await open({insecure:true});
    await insecure.page.getByText(/此页面不是安全环境/).waitFor();
    assert.deepEqual(insecure.seen,[]);
    for(const mode of [{invalid:true},{missingPart:true}]){
      const blocked=await open(mode);
      await blocked.page.getByText(/未找到完整且匹配/).waitFor();
      assert.equal(await blocked.page.locator("#installConsent").isDisabled(),true);
      assert.deepEqual(blocked.seen,["manifest"]);
    }
    console.log("PASS: nested static URLs, desktop and mobile, consent, picker after click only, unsupported/insecure, invalid/missing artifacts blocked");
  }finally{await browser.close();}
})().catch(e=>{console.error(e);process.exitCode=1;});
