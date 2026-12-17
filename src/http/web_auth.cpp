#include "web_auth.h"
#include "web_auth_core.h"
#include "config/config.h"
#include <LittleFS.h>
#include <freertos/semphr.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <mbedtls/sha256.h>
#include <mbedtls/base64.h>

namespace {
using namespace WebAuthCore;
constexpr char kCookie[] = "linkhub_session";
constexpr char kEarlyDecision[] = "linkhub.auth.admission";
constexpr char kFinalBody[] = "linkhub.auth.finalBody";
constexpr size_t kFormLimit = 16384;
SemaphoreHandle_t lockHandle;
Sessions sessions;
Failures failures;
uint8_t credentialDigest[TokenBytes]{};
uint8_t basicDigest[TokenBytes]{};
bool credentialsReady = false;
bool basicReady = false;

enum Decision : long { Allowed = 1, NeedLogin, Forbidden, RateLimited, BadForm, Unavailable };
struct Lock {
  Lock() { xSemaphoreTake(lockHandle, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(lockHandle); }
};

uint64_t seconds() { return static_cast<uint64_t>(esp_timer_get_time()) / 1000000; }
bool digest(const void* p, size_t n, uint8_t* out) {
  return mbedtls_sha256_ret(static_cast<const uint8_t*>(p), n, out, 0) == 0;
}

bool digestCredentials(const String& user, const String& pass, uint8_t* out) {
  // User and password are separate length-framed values; do not rely on a separator.
  uint32_t n[2] = {user.length(), pass.length()};
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  bool ok = !mbedtls_sha256_starts_ret(&ctx, 0)
         && !mbedtls_sha256_update_ret(&ctx, reinterpret_cast<const uint8_t*>(n), sizeof(n))
         && !mbedtls_sha256_update_ret(&ctx, reinterpret_cast<const uint8_t*>(user.c_str()), n[0])
         && !mbedtls_sha256_update_ret(&ctx, reinterpret_cast<const uint8_t*>(pass.c_str()), n[1])
         && !mbedtls_sha256_finish_ret(&ctx, out);
  mbedtls_sha256_free(&ctx);
  return ok;
}

const String& header(AsyncWebServerRequest* req, const char* name) {
  static const String empty;
  const auto* h = req->getHeader(name);
  return h ? h->value() : empty;
}

bool publicRead(AsyncWebServerRequest* req) {
  if (req->method() != HTTP_GET && req->method() != HTTP_HEAD) return false;
  const String& p = req->url();
  return p == "/api/health" || p == "/login" ||
      p == "/skills/esp32-sms-forwarder/SKILL.md";
}
bool bearerRoute(AsyncWebServerRequest* req) {
  const String& p = req->url();
  // The v1 controllers validate their own Bearer key. No web-session fallback.
  return p.startsWith("/api/v1/");
}
bool sameSiteContext(AsyncWebServerRequest* req, bool form) {
  // The board itself is HTTP-only. A third-party origin cannot set our
  // explicit fetch header without CORS; no CORS headers are configured.
  if (!req->host().length()) return false;
  const String here = "http://" + req->host();
  return browserContext(header(req, "Origin").c_str(), header(req, "Referer").c_str(),
                        header(req, "Sec-Fetch-Site").c_str(), here.c_str(), form,
                        header(req, "X-LinkHub-Request") == "1");
}

bool nonBrowserBasic(AsyncWebServerRequest* req) {
  if (!oldApiPath(req->url().c_str())) return false;
  for (const char* h : {"Cookie", "Origin", "Referer", "Sec-Fetch-Site", "Sec-Fetch-Mode",
                        "Sec-Fetch-Dest", "Sec-Fetch-User", "X-LinkHub-Request"}) {
    if (req->hasHeader(h)) return false;
  }
  const String& userAgent = header(req, "User-Agent");
  return !userAgent.startsWith("Mozilla/") &&
         strncasecmp(header(req, "Authorization").c_str(), "Basic ", 6) == 0;
}

bool sessionDigest(AsyncWebServerRequest* req, uint8_t* out) {
  char token[TokenBytes * 2];
  bool found = false;
  for (size_t i = 0; i < req->headers(); ++i) {
    const auto* h = req->getHeader(i);
    if (!h || !h->name().equalsIgnoreCase("Cookie")) continue;
    const String& cookies = h->value();
    const char* p = cookies.c_str();
    while (*p) {
      while (*p == ' ' || *p == '\t' || *p == ';') ++p;
      const char* end = strchr(p, ';');
      if (!end) end = p + strlen(p);
      if (size_t(end - p) > sizeof(kCookie) - 1 &&
          !strncmp(p, kCookie, sizeof(kCookie) - 1) && p[sizeof(kCookie) - 1] == '=') {
        p += sizeof(kCookie);
        if (found || size_t(end - p) != sizeof(token)) return false;
        for (size_t k = 0; k < sizeof(token); ++k)
          if (!((p[k] >= 'a' && p[k] <= 'f') || (p[k] >= '0' && p[k] <= '9'))) return false;
        memcpy(token, p, sizeof(token));
        found = true;
      }
      p = end;
    }
  }
  return found && digest(token, sizeof(token), out);
}

bool sessionValid(AsyncWebServerRequest* req) {
  uint8_t token[TokenBytes];
  if (!lockHandle || !sessionDigest(req, token)) return false;
  Lock lock;
  return sessions.use(token, seconds());
}

Decision formAdmission(AsyncWebServerRequest* req) {
  if (!sameSiteContext(req, true)) return Forbidden;
  if (!req->contentLength() || req->contentLength() > kFormLimit ||
      !req->contentType().equalsIgnoreCase("application/x-www-form-urlencoded")) return BadForm;
  return Allowed;
}

Decision authorize(AsyncWebServerRequest* req, bool recordFailure) {
  const bool isPost = req->method() == HTTP_POST;
  const String& p = req->url();
  if (publicRead(req) || bearerRoute(req)) return Allowed;
  if (isPost && p == "/login") return formAdmission(req);
  if (isPost && p == "/logout") return sameSiteContext(req, true) ? Allowed : Forbidden;
  if (!lockHandle) return Unavailable;
  if (sessionValid(req)) {
    const bool safeRead = (req->method() == HTTP_GET || req->method() == HTTP_HEAD) &&
                         !legacyActionGet(p.c_str());
    return safeRead || sameSiteContext(req, false) ? Allowed : Forbidden;
  }
  if (nonBrowserBasic(req)) {
    const auto now = seconds();
    const uint32_t ip = static_cast<uint32_t>(req->client()->remoteIP());
    Lock lock;
    if (failures.limited(ip, now)) return RateLimited;
    const String& raw = header(req, "Authorization");
    uint8_t supplied[TokenBytes];
    if (basicReady && raw.length() <= kFormLimit &&
        digest(raw.c_str() + 6, raw.length() - 6, supplied) &&
        sameBytes(supplied, basicDigest, sizeof(supplied))) return Allowed;
    if (recordFailure) failures.failed(ip, now);
  }
  return NeedLogin;
}

void privateHeaders(AsyncWebServerResponse* r) {
  r->addHeader("Cache-Control", "no-store, max-age=0", true);
  r->addHeader("X-Content-Type-Options", "nosniff");
  r->addHeader("X-Frame-Options", "DENY");
  r->addHeader("Referrer-Policy", "same-origin");
}

bool safePage(const String& path) {
  return strlen(path.c_str()) == path.length() && pagePath(path.c_str());
}

String loginUrl(const String& next, const char* error = nullptr) {
  String url = "/login";
  if (error) url += String("?error=") + error;
  if (next != "/" && safePage(next)) {
    url += error ? "&next=" : "?next=";
    url += next;  // Exact allowlist, no query, fragment or encoding metacharacters.
  }
  return url;
}

void redirect(AsyncWebServerRequest* req, int code, const String& url, const String& cookie = String()) {
  auto* r = req->beginResponse(code, "text/plain", "");
  r->addHeader("Location", url);
  if (cookie.length()) r->addHeader("Set-Cookie", cookie);
  privateHeaders(r);
  req->send(r);
}

void deny(AsyncWebServerRequest* req, Decision result) {
  if (result == NeedLogin && req->method() == HTTP_GET && safePage(req->url())) {
    redirect(req, 302, loginUrl(req->url()));
    return;
  }
  const int code = result == Forbidden ? 403 : result == RateLimited ? 429 :
                   result == BadForm ? 400 : result == Unavailable ? 503 : 401;
  const char* message = result == Forbidden ? "{\"ok\":false,\"error\":\"same_origin_required\"}" :
      result == RateLimited ? "{\"ok\":false,\"error\":\"rate_limited\"}" :
      result == BadForm ? "{\"ok\":false,\"error\":\"invalid_form\"}" :
      result == Unavailable ? "{\"ok\":false,\"error\":\"service_unavailable\"}" :
                             "{\"ok\":false,\"error\":\"authentication_required\"}";
  auto* r = req->beginResponse(code, "application/json", message);
  if (result == RateLimited) r->addHeader("Retry-After", "60");
  privateHeaders(r);
  req->send(r);  // Never advertise WWW-Authenticate; browsers must not open a dialog.
}

// ESPAsyncWebServer can call body callbacks before server middleware. Select a
// trivial rejection handler at header completion so denied requests never reach
// protected callbacks (or allocate native form fields).
class AdmissionGate : public AsyncWebHandler {
public:
  bool canHandle(AsyncWebServerRequest* req) const override {
    const auto d = authorize(req, true);
    req->setAttribute(kEarlyDecision, static_cast<long>(d));
    return d != Allowed;
  }
  bool isRequestHandlerTrivial() const override { return true; }
  void handleRequest(AsyncWebServerRequest* req) override {
    deny(req, static_cast<Decision>(req->getAttribute(kEarlyDecision, long(Forbidden))));
  }
};

AsyncMiddlewareFunction middleware([](AsyncWebServerRequest* req, ArMiddlewareNext next) {
  const auto admission = static_cast<Decision>(req->getAttribute(kEarlyDecision, long(Forbidden)));
  if (admission != Allowed) {
    // The rejected request was routed only to AdmissionGate.
    return next();
  }
  if (!req->getAttribute(kFinalBody, false)) {
    const auto d = authorize(req, false);
    if (d != Allowed) {
      deny(req, d);
      return;
    }
  }
  next();
  if (!publicRead(req) && !bearerRoute(req)) {
    if (auto* r = req->getResponse()) privateHeaders(r);
  }
});
}  // namespace

void WebAuth::refreshCredentials() {
  if (!lockHandle) return;
  Lock lock;
  uint8_t next[TokenBytes];
  const bool ready = config.webUser.length() && config.webPass.length() &&
                     digestCredentials(config.webUser, config.webPass, next);
  if (ready != credentialsReady || (ready && !sameBytes(next, credentialDigest, sizeof(next)))) {
    sessions.revokeAll();
    if (ready) memcpy(credentialDigest, next, sizeof(next));
    else memset(credentialDigest, 0, sizeof(credentialDigest));
    credentialsReady = ready;
  }
  basicReady = false;
  if (!ready || config.webUser.indexOf(':') >= 0) return;
  String joined = config.webUser + ":" + config.webPass;
  const size_t size = ((joined.length() + 2) / 3) * 4 + 1;
  if (joined.length() != config.webUser.length() + config.webPass.length() + 1 || size > kFormLimit) return;
  auto* base64 = static_cast<uint8_t*>(malloc(size));
  size_t used = 0;
  if (base64) {
    basicReady = mbedtls_base64_encode(base64, size, &used,
        reinterpret_cast<const uint8_t*>(joined.c_str()), joined.length()) == 0 &&
        digest(base64, used, basicDigest);
    memset(base64, 0, size);
    free(base64);
  }
}

void WebAuth::install(AsyncWebServer& server) {
  lockHandle = xSemaphoreCreateMutex();
  refreshCredentials();
  server.addHandler(new AdmissionGate());
  server.addMiddleware(&middleware);
}

ArBodyHandlerFunction WebAuth::protectedBody(ArBodyHandlerFunction handler) {
  return [handler](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (req->getAttribute(kEarlyDecision, long(Forbidden)) != Allowed) return;
    const auto d = authorize(req, false);
    if (d != Allowed) return;
    if (total && index + len == total) req->setAttribute(kFinalBody, true);
    handler(req, data, len, index, total);
  };
}

void WebAuth::loginPage(AsyncWebServerRequest* req) {
  String next = req->hasParam("next") ? req->getParam("next")->value() : "/";
  if (!safePage(next)) next = "/";
  if (sessionValid(req)) {
    redirect(req, 302, next);
    return;
  }
  if (!LittleFS.exists("/login.html.gz")) {
    deny(req, Unavailable);
    return;
  }
  auto* r = req->beginResponse(LittleFS, "/login.html.gz", "text/html; charset=utf-8");
  if (!r) { deny(req, Unavailable); return; }
  r->addHeader("Content-Encoding", "gzip");
  r->addHeader("Content-Security-Policy",
      "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; form-action 'self'; base-uri 'none'; frame-ancestors 'none'");
  privateHeaders(r);
  req->send(r);
}

void WebAuth::login(AsyncWebServerRequest* req) {
  if (!lockHandle) { redirect(req, 303, loginUrl("/", "unavailable")); return; }
  const auto form = formAdmission(req);
  if (form != Allowed) { deny(req, form); return; }
  const auto* user = req->getParam("username", true);
  const auto* pass = req->getParam("password", true);
  const auto* dest = req->getParam("next", true);
  String next = dest && safePage(dest->value()) ? dest->value() : String("/");
  const auto now = seconds();
  const uint32_t ip = static_cast<uint32_t>(req->client()->remoteIP());
  const char* err = nullptr;
  char token[TokenBytes * 2 + 1]{};
  {
    Lock lock;
    uint8_t supplied[TokenBytes];
    if (!credentialsReady) err = "unavailable";
    else if (failures.limited(ip, now)) err = "rate";
    else if (!user || !pass || !digestCredentials(user->value(), pass->value(), supplied) ||
             !sameBytes(supplied, credentialDigest, sizeof(supplied))) {
      failures.failed(ip, now);
      err = "invalid";
    } else {
      uint8_t random[TokenBytes], previous[TokenBytes];
      esp_fill_random(random, sizeof(random));
      constexpr char hex[] = "0123456789abcdef";
      for (size_t i = 0; i < sizeof(random); ++i) {
        token[2*i] = hex[random[i] >> 4];
        token[2*i+1] = hex[random[i] & 0xF];
      }
      if (!digest(token, sizeof(token)-1, supplied)) err = "unavailable";
      else {
        if (sessionDigest(req, previous)) sessions.revoke(previous);
        sessions.issue(supplied, now);
      }
    }
  }
  if (err) { redirect(req, 303, loginUrl(next, err)); return; }
  redirect(req, 303, next, String(kCookie) + "=" + token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=43200");
}

void WebAuth::logout(AsyncWebServerRequest* req) {
  if (!sameSiteContext(req, true)) { deny(req, Forbidden); return; }
  uint8_t hash[TokenBytes];
  if (lockHandle && sessionDigest(req, hash)) {
    Lock lock;
    sessions.revoke(hash);
  }
  redirect(req, 303, "/login", String(kCookie) + "=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
}
