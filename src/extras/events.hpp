// Event rules: what they match, whom they notify, and the background sender of webhooks.
// Writer::commit carries out the rules inside the request's transaction. Webhooks are only queued there (table nbx_webhook)
// and shown as jobs, so a change never waits for a receiver and nothing is lost in a restart. Nothing is sent twice either:
// a webhook cut off halfway counts as failed.
#pragma once
#include <memory>
#include <string>
#include <thread>

#include "core/db.hpp"

namespace nbx {

void prepare_events(Db& db);  // adds the queue to databases that lack it

// The "conditions" of a rule. Checking throws std::invalid_argument, matching throws std::runtime_error if they do not fit the data.
void check_conditions(const Json& rules);
bool conditions_match(const Json& rules, const Json& data);

std::string render_text(const std::string& source, const Json& context);  // a Jinja template
std::string signature(const std::string& body, const std::string& secret);

struct WebAddress { std::string origin, path, user, password; bool has_user = false; };  // origin: "https://host:port"
WebAddress web_address(const std::string& url);  // http and https only; throws std::runtime_error
WebAddress redirected(const WebAddress& from, const std::string& to);  // where a Location header leads

struct Delivery { bool ok = false; std::string error; Json status; };

// One thread that sends what is queued, oldest first. Stopping lets the current webhook finish for a moment, then cuts it off.
class WebhookSender {
public:
    explicit WebhookSender(std::string database);
    ~WebhookSender();
    WebhookSender(const WebhookSender&) = delete;
    WebhookSender& operator=(const WebhookSender&) = delete;
    static void wake();  // there is something in the queue
    struct State;

private:
    std::shared_ptr<State> state_;
    std::thread thread_;
};

}  // namespace nbx
