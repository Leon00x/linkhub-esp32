const { readFileSync } = require('node:fs');
const { test } = require('node:test');
const assert = require('node:assert/strict');
const vm = require('node:vm');

const html = readFileSync('data/tools-ota.html', 'utf8');
const js = [...html.matchAll(/<script>([\s\S]*?)<\/script>/g)].at(-1)[1];
const tick = () => new Promise(resolve => setImmediate(resolve));

function boot(initial, ok = true) {
  const version = { textContent: '' };
  const calls = [];
  vm.runInNewContext(js, {
    document: { getElementById(id) {
      assert.equal(id, 'otaCurVer');
      return version;
    } },
    SMSF: { async read(url) {
      calls.push(url);
      if (!ok) throw new Error('HTTP 503');
      return initial;
    } },
  });
  return { version, calls };
}

test('read the installed version once without displaying release results', async () => {
  const ctx = boot({ currentVersion: '1.0.0-test', latestVersion: 'unrelated', state: 'success' });
  await tick();
  assert.equal(ctx.version.textContent, '1.0.0-test');
  assert.deepEqual(ctx.calls, ['/api/ota/status']);
});

test('show distinct missing-version and request-failure states', async () => {
  const missing = boot({ currentVersion: ' ' });
  const failure = boot({}, false);
  await tick();
  assert.equal(missing.version.textContent, '未知');
  assert.equal(failure.version.textContent, '读取失败，请刷新重试');
  assert.equal(failure.calls.length, 1);
});

test('the console is USB-only, with explicit protections for user data', () => {
  const shared = readFileSync('data/shared.js', 'utf8');
  assert.match(shared, /\["\/tools\/ota", "固件版本"/);
  assert.match(html, /USB 刷写/);
  assert.match(html, /网页文件和用户数据分开存放/);
  assert.doesNotMatch(html, /<input|<button|\/api\/ota\/(?:upload|start)|FormData|setInterval|window\.location.reload/);
});

test('all legacy mutation routes are hard-denied without upload callbacks', () => {
  const controller = readFileSync('src/http/controllers/ota.cpp', 'utf8');
  const routes = readFileSync('src/http/http_server.cpp', 'utf8');
  assert.match(controller, /otaDisabledController\([^)]*\)\s*\{\s*JsonResp::err\(request, 403,/);
  assert.match(controller, /otaVersionController\([^)]*\)\s*\{\s*otaStatusController\(request\)/);
  for (const route of ['start', 'upload', 'upload-fs']) {
    assert.match(routes, new RegExp('server\\.on\\("/api/ota/' + route + '",\\s*HTTP_POST,\\s*otaDisabledController\\)'));
  }
  assert.doesNotMatch(routes, /otaUpload(?:Fs)?ChunkController/);
});
