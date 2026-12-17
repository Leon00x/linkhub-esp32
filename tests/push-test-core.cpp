#include "../src/push/push_test_state.h"
#include "../src/push/push_test_result.h"
#include "../src/http/web_auth_core.h"
#include <assert.h>
#include <string.h>

using namespace PushTestState;
using PushTestResult::Ack;

static bool accepted(Ack ack, const char* body, int status = 200) {
  return PushTestResult::accepted(status, ack, body, strlen(body));
}

int main() {
  assert(!WebAuthCore::oldApiPath("/api/push/test"));
  Jobs jobs;
  uint32_t id = 0, id2 = 0;
  assert(jobs.start(10, id) == Admission::Ok && id > 0 && jobs.get(id, 10) == State::Queued);
  assert(jobs.start(500, id2) == Admission::Busy && id2 == 0);
  jobs.running(id);
  jobs.complete(id + 1, true, 600);
  assert(jobs.get(id, 600) == State::Running);
  jobs.complete(id, false, 605);
  assert(jobs.get(id, 606) == State::Failed);
  assert(jobs.start(14999, id2) == Admission::Cooldown);
  assert(jobs.start(15010, id2) == Admission::Ok && id2 != id);
  jobs.running(id2);
  jobs.complete(id2, true, 15020);
  assert(jobs.get(id2, 15021) == State::Accepted);
  assert(jobs.get(id, 605 + kRetentionMs - 1) == State::Failed);
  assert(jobs.get(id, 605 + kRetentionMs) == State::Unknown);
  assert(jobs.get(0, 9) == State::Unknown);
  const uint32_t nearWrap = UINT32_MAX - 500;
  Jobs wrap;
  assert(wrap.start(nearWrap, id) == Admission::Ok);
  wrap.complete(id, false, nearWrap + 200);
  assert(wrap.start(300, id) == Admission::Cooldown);
  assert(wrap.start(15000, id) == Admission::Ok);

  assert(accepted(Ack::Http, "", 202));
  assert(!accepted(Ack::Http, "", 302));
  assert(!accepted(Ack::Http, "", -1));
  assert(accepted(Ack::Bark, "{\"code\":200,\"message\":\"success\"}"));
  assert(!accepted(Ack::Bark, "{\"code\":400,\"message\":\"provider rejected\"}"));
  assert(!accepted(Ack::Bark, "{\"code\":200}", 503));
  assert(!accepted(Ack::Bark, "{}"));
  assert(!accepted(Ack::Bark, "{\"code\":\"200\"}"));
  assert(!accepted(Ack::Bark, "malformed"));
  assert(accepted(Ack::DingTalk, "{\"errcode\":0}"));
  assert(!accepted(Ack::WechatWork, "{\"errcode\":93000}"));
  assert(accepted(Ack::PushPlus, "{\"code\":200}"));
  assert(accepted(Ack::ServerChan, "{\"code\":0}"));
  assert(accepted(Ack::Feishu, "{\"StatusCode\":0}"));
  assert(accepted(Ack::Feishu, "{\"code\":0}"));
  assert(!accepted(Ack::Feishu, "{\"code\":42,\"StatusCode\":0}"));
  assert(accepted(Ack::Telegram, "{\"ok\":true}"));
  assert(!accepted(Ack::Telegram, "{\"ok\":false}"));
}
