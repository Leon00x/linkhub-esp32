#include "../src/http/web_auth_core.h"
#include <initializer_list>
#include <assert.h>
using namespace WebAuthCore;

int main() {
  assert(pagePath("/wifi") && pagePath("/") && pagePath("/tools/ota"));
  for (auto x : {"//other.test", "/%2Fother", "/wifi?q=1", "/\\evil.test", "/login",
                 "/api/status", "/\r\nLocation: //evil.test"}) assert(!pagePath(x));
  assert(oldApiPath("/api/status") && oldApiPath("/at/session"));
  assert(!oldApiPath("/wifi") && !oldApiPath("/api/v1/status") && !oldApiPath("/api/push/test"));
  assert(legacyActionGet("/flight") && legacyActionGet("/at") && legacyActionGet("/api/wifi/scan"));
  assert(!legacyActionGet("/api/health") && !legacyActionGet("/api/status"));
  const char* local = "http://192.0.2.1";
  assert(browserContext(local, "", "", local, true, false));
  assert(browserContext("", "http://192.0.2.1/settings", "", local, true, false));
  assert(browserContext("", "", "same-origin", local, true, false));
  assert(!browserContext("", "", "", local, true, false));
  assert(!browserContext("http://example.test", "", "cross-site", local, true, true));
  assert(!browserContext("null", "", "same-origin", local, true, false));
  assert(!browserContext("http://192.0.2.1:8080", "", "", local, false, true));
  assert(!browserContext("", "http://192.0.2.1.attacker.test/wifi", "", local, true, false));
  assert(!browserContext(local, "", "same-origin", local, false, false));
  assert(browserContext(local, "", "same-origin", local, false, true));
  Sessions s;
  uint8_t d[TokenBytes]{}, invalid[TokenBytes]{};
  d[0] = 1; invalid[31] = 9;
  assert(!s.use(d, 10));
  s.issue(d, 10);
  assert(!s.use(invalid, 11));
  assert(s.use(d, 20));
  assert(!s.use(d, 20 + IdleLifetime));
  s.issue(d, 5000);
  for (uint64_t t = 5010; t < 5000 + SessionLifetime; t += (IdleLifetime - 10)) assert(s.use(d, t));
  assert(!s.use(d, 5000 + SessionLifetime));
  s.issue(d, 52000); s.issue(invalid, 52001);
  s.revoke(d);
  assert(!s.use(d, 52002) && s.use(invalid, 52002));
  s.revokeAll();
  assert(!s.use(invalid, 52003));
  uint8_t d2[TokenBytes]{};
  for (int i=0; i<7; ++i) { d2[0]=i; s.issue(d2, 53000+i); }
  d2[0]=0; assert(!s.use(d2,53007));
  d2[0]=1; assert(s.use(d2,53007));
  Failures f;
  for (int i=0; i<6; ++i) { assert(!f.limited(123,100)); f.failed(123,100); }
  assert(f.limited(123,100) && !f.limited(456,100));
  assert(!f.limited(123,160));
  for (unsigned i=0; i<30; ++i) f.failed(i+1000,200);
  assert(f.limited(999,200) && !f.limited(999,260));
}
