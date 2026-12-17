#include "push_channels.h"
#include "push_test_result.h"
#include <new>
#include "../logger/logger.h"
#include "sms/sms.h"
#include "../utils/http.h"
#include <ArduinoJson.h>
#include <mbedtls/md.h>
#include <base64.h>

// ---------- helpers ----------

static String urlEncode(const String& str) {
  String encoded;
  for (unsigned int i = 0; i < str.length(); i++) {
    unsigned char c = (unsigned char)str.charAt(i);
    if (c == ' ') {
      encoded += '+';
    } else if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      encoded += (char)c;
    } else {
      char buf[4];
      snprintf(buf, sizeof(buf), "%%%02X", c);
      encoded += buf;
    }
  }
  return encoded;
}

static String computeHmacSha256Base64(const String& key, const String& data) {
  uint8_t hmacResult[32];
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_md_hmac_starts(&ctx, (const unsigned char*)key.c_str(), key.length());
  mbedtls_md_hmac_update(&ctx, (const unsigned char*)data.c_str(), data.length());
  mbedtls_md_hmac_finish(&ctx, hmacResult);
  mbedtls_md_free(&ctx);
  return base64::encode(hmacResult, 32);
}

static String dingtalkSign(const String& secret, int64_t timestamp) {
  return urlEncode(computeHmacSha256Base64(secret, String(timestamp) + "\n" + secret));
}

static int64_t getUtcMillis() {
  struct timeval tv;
  if (gettimeofday(&tv, NULL) == 0) {
    return (int64_t)tv.tv_sec * 1000LL + tv.tv_usec / 1000;
  }
  return (int64_t)time(nullptr) * 1000LL;
}

// 上次 HTTP 请求完成的时刻（millis()）；0 表示尚未发送过任何请求。
static unsigned long s_lastHttpEndMs = 0;

// 等待冷却间隔后创建 HttpSession，给 TCP/TLS 栈足够的资源释放时间。
// 失败（连接无法建立）时返回 nullptr。
static std::unique_ptr<HttpSession> request(const String& url, bool diagnostic) {
  if (diagnostic) return std::unique_ptr<HttpSession>(HttpSession::request(url, true));
  unsigned long now = millis();
  if (s_lastHttpEndMs > 0 && now - s_lastHttpEndMs < HTTP_COOLDOWN_MS) {
    delay(HTTP_COOLDOWN_MS - (now - s_lastHttpEndMs));
  }
  return std::unique_ptr<HttpSession>(HttpSession::request(url));
}

namespace {
class BoundedBody : public Stream {
  static constexpr size_t kMax = 4096;
  std::unique_ptr<char[]> buffer_{new (std::nothrow) char[kMax + 1]};
  size_t length_ = 0;
  uint32_t startedAt_ = millis();
public:
  bool availableBuffer() const { return bool(buffer_); }
  const char* data() const { return buffer_.get(); }
  size_t size() const { return length_; }
  bool acceptsLength(int size) const { return size <= static_cast<int>(kMax); }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* buf, size_t n) override {
    if (!buffer_ || n > kMax - length_ || millis() - startedAt_ > 12000) return 0;
    memcpy(buffer_.get() + length_, buf, n);
    length_ += n;
    buffer_[length_] = 0;
    return n;
  }
};

using PushTestResult::Ack;

bool diagnosticAck(HttpSession* session, int code, Ack ack) {
  if (code < 200 || code >= 300) return false;
  if (ack == Ack::Http) return true;
  BoundedBody body;
  if (!body.availableBuffer() || !body.acceptsLength(session->http()->getSize()) ||
      session->http()->writeToStream(&body) <= 0) return false;
  return PushTestResult::accepted(code, ack, body.data(), body.size());
}
} // namespace

// 记录响应结果并更新冷却时间戳；失败时额外打印首 120 字节响应 body，便于定位原因。
static bool isResponseSuccessful(HttpSession* session, int code, bool diagnostic, Ack ack = Ack::Http) {
  if (diagnostic) return diagnosticAck(session, code, ack);
  if (code >= 200 && code < 300) {
    LOG("PUSHCH", "响应码: %d 成功", code);
  } else {
    String resp = session->http()->getString();
    if (resp.length() > 120) resp = resp.substring(0, 120) + "...";
    LOG("PUSHCH", "响应码: %d 失败，响应体: %s", code, resp.c_str());
  }
  s_lastHttpEndMs = millis();
  return code >= 200 && code < 300;
}

// ---------- channel implementations ----------

bool PushChannels::sendPostJson(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  auto session = request(ch.url, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  String body;
  if (message.type == PUSH_BODY_CUSTOM) {
    body = message.content;
  } else {
    JsonDocument doc;
    doc["sender"]    = sender;
    doc["message"]   = message.content;
    doc["timestamp"] = timestamp;
    serializeJson(doc, body);
  }

  if (!message.diagnostic) LOG("PUSHCH", "POST JSON to %s: %s", ch.url.c_str(), body.c_str());
  int code = session->http()->POST(body);
  return isResponseSuccessful(session.get(), code, message.diagnostic);
}

bool PushChannels::sendBark(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  auto session = request(ch.url, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  JsonDocument doc;
  // 密钥只用于固定的官方端点，不进入通道模板、配置导出或日志。
  const bool officialPush = ConfigStore::isOfficialBark(ch);
  if (officialPush) {
    if (!ch.barkDeviceKey.length()) return false;
    doc["device_key"] = ch.barkDeviceKey;
    if (ch.barkGroup.length()) doc["group"] = ch.barkGroup;
    if (ch.barkTtl) doc["ttl"] = ch.barkTtl;
  }
  // key1 已由调用方渲染，非空时作为自定义标题，否则回退到发件人号码
  String title = !message.diagnostic && ch.key1.length() > 0 ? ch.key1 : sender;
  doc["title"] = title;
  doc["body"]  = message.content;
  String body;
  serializeJson(doc, body);

  if (doc.overflowed()) return false;
  int code = session->http()->POST(body);
  if (officialPush) {
    if (message.diagnostic) return diagnosticAck(session.get(), code, Ack::Bark);
    s_lastHttpEndMs = millis();
    JsonDocument result;
    bool ok = code == 200 && !deserializeJson(result, session->http()->getString())
              && result["code"].as<int>() == 200;
    if (!message.diagnostic) LOG("PUSHCH", "Bark HTTP %d, %s", code, ok ? "已接受" : "失败");
    return ok;
  }
  return isResponseSuccessful(session.get(), code, message.diagnostic);
}

bool PushChannels::sendGet(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  String url = ch.url;
  url += (url.indexOf('?') == -1) ? "?" : "&";
  url += "sender=" + urlEncode(sender);
  url += "&message=" + urlEncode(message.content);
  url += "&timestamp=" + urlEncode(timestamp);

  if (!message.diagnostic) LOG("PUSHCH", "GET %s", url.c_str());
  auto session = request(url, message.diagnostic);
  if (!session) return false;
  int code = session->http()->GET();
  return isResponseSuccessful(session.get(), code, message.diagnostic);
}

bool PushChannels::sendDingtalk(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  String webhookUrl = ch.url;

  if (ch.key1.length() > 0) {
    int64_t ts = getUtcMillis();
    String sign = dingtalkSign(ch.key1, ts);
    webhookUrl += (webhookUrl.indexOf('?') == -1) ? "?" : "&";
    char tsBuf[21];
    snprintf(tsBuf, sizeof(tsBuf), "%lld", ts);
    webhookUrl += "timestamp=" + String(tsBuf) + "&sign=" + sign;
  }

  auto session = request(webhookUrl, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  String content = message.type == PUSH_BODY_CUSTOM ? message.content : ("📱短信通知\n发送者: " + sender + "\n内容: " + message.content + "\n时间: " + timestamp);

  JsonDocument doc;
  doc["msgtype"] = "text";
  doc["text"]["content"] = content;
  String body;
  serializeJson(doc, body);

  if (!message.diagnostic) LOG("PUSHCH", "DingTalk: %s", body.c_str());
  int code = session->http()->POST(body);
  return isResponseSuccessful(session.get(), code, message.diagnostic, Ack::DingTalk);
}

bool PushChannels::sendPushPlus(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  String url = ch.url.length() > 0 ? ch.url : "http://www.pushplus.plus/send";
  auto session = request(url, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  String channelValue = "wechat";
  if (ch.key2.length() > 0) {
    if (ch.key2 == "wechat" || ch.key2 == "extension" || ch.key2 == "app") {
      channelValue = ch.key2;
    } else {
      if (!message.diagnostic) LOG("PUSHCH", "Invalid PushPlus channel '%s'. Using default 'wechat'.", ch.key2.c_str());
    }
  }

  String content = message.type == PUSH_BODY_CUSTOM ? message.content : ("<b>发送者:</b> " + sender + "<br><b>时间:</b> " + timestamp + "<br><b>内容:</b><br>" + message.content);

  JsonDocument doc;
  doc["token"]   = ch.key1;
  doc["title"]   = message.diagnostic ? sender : "短信来自: " + sender;
  doc["content"] = content;
  doc["channel"] = channelValue;
  String body;
  serializeJson(doc, body);

  if (!message.diagnostic) LOG("PUSHCH", "PushPlus: %s", body.c_str());
  int code = session->http()->POST(body);
  return isResponseSuccessful(session.get(), code, message.diagnostic, Ack::PushPlus);
}

bool PushChannels::sendServerChan(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  String url = ch.url.length() > 0 ? ch.url : ("https://sctapi.ftqq.com/" + ch.key1 + ".send");
  auto session = request(url, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/x-www-form-urlencoded");

  String desp = message.type == PUSH_BODY_CUSTOM ? message.content : ("**发送者:** " + sender + "\n\n**时间:** " + timestamp + "\n\n**内容:**\n\n" + message.content);
  String postData = "title=" + urlEncode(message.diagnostic ? sender : "短信来自: " + sender);
  postData += "&desp=" + urlEncode(desp);

  if (!message.diagnostic) LOG("PUSHCH", "Server酱: %s", postData.c_str());
  int code = session->http()->POST(postData);
  return isResponseSuccessful(session.get(), code, message.diagnostic, Ack::ServerChan);
}

bool PushChannels::sendCustom(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  // 类型7（POST请求）：使用 message.content（可为空，FR-008: 留空时发送空 POST body）
  auto session = request(ch.url, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  String body = message.content;
  if (!message.diagnostic) LOG("PUSHCH", "POST请求: %s，body长度: %d", ch.url.c_str(), body.length());
  int code = session->http()->POST(body);
  return isResponseSuccessful(session.get(), code, message.diagnostic);
}

bool PushChannels::sendFeishu(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  auto session = request(ch.url, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  JsonDocument doc;

  if (ch.key1.length() > 0) {
    int64_t ts = time(nullptr);
    doc["timestamp"] = String(ts);
    doc["sign"]      = computeHmacSha256Base64(ch.key1, String(ts) + "\n" + ch.key1);
  }

  String text = message.type == PUSH_BODY_CUSTOM ? message.content : ("📱短信通知\n发送者: " + sender + "\n内容: " + message.content + "\n时间: " + timestamp);
  doc["msg_type"]        = "text";
  doc["content"]["text"] = text;

  String body;
  serializeJson(doc, body);

  if (!message.diagnostic) LOG("PUSHCH", "飞书: %s", body.c_str());
  int code = session->http()->POST(body);
  return isResponseSuccessful(session.get(), code, message.diagnostic, Ack::Feishu);
}

bool PushChannels::sendGotify(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  String url = ch.url;
  if (!url.endsWith("/")) url += "/";
  url += "message?token=" + ch.key1;
  auto session = request(url, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  String msg = message.type == PUSH_BODY_CUSTOM ? message.content : (message.content + "\n\n时间: " + timestamp);
  JsonDocument doc;
  doc["title"]    = message.diagnostic ? sender : "短信来自: " + sender;
  doc["message"]  = msg;
  doc["priority"] = 5;
  String body;
  serializeJson(doc, body);

  if (!message.diagnostic) LOG("PUSHCH", "Gotify: %s", body.c_str());
  int code = session->http()->POST(body);
  return isResponseSuccessful(session.get(), code, message.diagnostic);
}

bool PushChannels::sendTelegram(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  String baseUrl = ch.url.length() > 0 ? ch.url : "https://api.telegram.org";
  if (baseUrl.endsWith("/")) baseUrl.remove(baseUrl.length() - 1);
  String url = baseUrl + "/bot" + ch.key2 + "/sendMessage";
  auto session = request(url, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  String text = message.type == PUSH_BODY_CUSTOM ? message.content : ("📱短信通知\n发送者: " + sender + "\n内容: " + message.content + "\n时间: " + timestamp);
  JsonDocument doc;
  doc["chat_id"] = ch.key1;
  doc["text"]    = text;
  String body;
  serializeJson(doc, body);

  if (!message.diagnostic) LOG("PUSHCH", "Telegram: %s", body.c_str());
  int code = session->http()->POST(body);
  return isResponseSuccessful(session.get(), code, message.diagnostic, Ack::Telegram);
}

bool PushChannels::sendWechatWork(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  String webhookUrl = ch.url;

  if (ch.key1.length() > 0) {
    int64_t ts = getUtcMillis();
    char tsBuf[21];
    snprintf(tsBuf, sizeof(tsBuf), "%lld", ts);
    webhookUrl += (webhookUrl.indexOf('?') == -1) ? "?" : "&";
    webhookUrl += "timestamp=" + String(tsBuf) + "&sign=" + urlEncode(computeHmacSha256Base64(ch.key1, String(tsBuf) + "\n" + ch.key1));
  }

  auto session = request(webhookUrl, message.diagnostic);
  if (!session) return false;
  session->http()->addHeader("Content-Type", "application/json");

  String content = message.type == PUSH_BODY_CUSTOM ? message.content : ("📱短信通知\n发件人: " + sender + "\n内容: " + message.content + "\n时间: " + timestamp);
  JsonDocument doc;
  doc["msgtype"] = "text";
  doc["text"]["content"] = content;
  String body;
  serializeJson(doc, body);

  if (!message.diagnostic) LOG("PUSHCH", "企业微信: %s", body.c_str());
  int code = session->http()->POST(body);
  return isResponseSuccessful(session.get(), code, message.diagnostic, Ack::WechatWork);
}

bool PushChannels::sendSmsPush(const PushChannel& ch, const String& sender, const PushBody& message, const String& timestamp) {
  String content = message.type == PUSH_BODY_CUSTOM ? message.content : ("[转发]发件人: " + sender + "\n内容: " + message.content);
  // Sms::sendPDU 内部自动处理长短信拆分，无需手动截断
  LOG("PUSHCH", "SMS备份推送到: %s", ch.url.c_str());
  bool ok = Sms::sendPDU(ch.url.c_str(), content.c_str());
  if (!ok) LOG("PUSHCH", "SMS备份推送失败");
  return ok;
}


// Keep diagnostics separate from the SMS queue, history, retries and templates.
bool PushChannels::sendDiagnostic(const PushChannel& saved) {
  const String sender("LinkHub 测试通知");
  const String timestamp("");
  const PushBody plain{PUSH_BODY_CUSTOM, "这是一条 LinkHub 推送测试，不含短信内容。", true};
  if (!sender.length() || !plain.content.length()) return false;
  switch (saved.type) {
    case PUSH_TYPE_POST_JSON:
    case PUSH_TYPE_CUSTOM: {
      const PushBody sample{PUSH_BODY_CUSTOM,
          "{\"type\":\"linkhub.push_test\",\"message\":\"Synthetic notification, no SMS content.\"}", true};
      if (!sample.content.length()) return false;
      return saved.type == PUSH_TYPE_POST_JSON
          ? sendPostJson(saved, sender, sample, timestamp) : sendCustom(saved, sender, sample, timestamp);
    }
    case PUSH_TYPE_BARK:        return sendBark(saved, sender, plain, timestamp);
    case PUSH_TYPE_GET:         return sendGet(saved, sender, plain, timestamp);
    case PUSH_TYPE_DINGTALK:    return sendDingtalk(saved, sender, plain, timestamp);
    case PUSH_TYPE_PUSHPLUS:    return sendPushPlus(saved, sender, plain, timestamp);
    case PUSH_TYPE_SERVERCHAN:  return sendServerChan(saved, sender, plain, timestamp);
    case PUSH_TYPE_FEISHU:      return sendFeishu(saved, sender, plain, timestamp);
    case PUSH_TYPE_GOTIFY:      return sendGotify(saved, sender, plain, timestamp);
    case PUSH_TYPE_TELEGRAM:    return sendTelegram(saved, sender, plain, timestamp);
    case PUSH_TYPE_WECHAT_WORK: return sendWechatWork(saved, sender, plain, timestamp);
    default: return false;
  }
}
