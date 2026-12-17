#pragma once
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Arduino.h>

// RAII 封装：在堆上管理 HTTPClient + WiFiClientSecure 的完整生命周期。
// 用法：
//   auto session = HttpSession::request(url);
//   int code = session->http()->GET();
//   // 离开作用域时自动调用 end() 并释放 TLS 上下文
// 官方 Bark /push 使用受信任的根证书，其余端点保留上游的 TLS 策略。
constexpr char kBarkPushUrl[] = "https://api.day.app/push";
class HttpSession {
public:
    // 工厂函数：创建并初始化会话（自动 begin），失败时返回 nullptr
    static HttpSession* request(const String& url, bool diagnostic = false);

    ~HttpSession();  // 调用 http.end()，释放 _http 和 _tls

    // 底层 HTTPClient 访问器：session->http()->GET() / addHeader(...) 等
    HTTPClient* http() { return _http; }

    // 禁止拷贝，防止双重释放
    HttpSession(const HttpSession&)            = delete;
    HttpSession& operator=(const HttpSession&) = delete;

private:
    HttpSession() = default;
    HTTPClient*       _http = nullptr;
    WiFiClientSecure* _tls  = nullptr;
};
