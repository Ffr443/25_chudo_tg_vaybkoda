#include "api_client.h"
#include "json.h"

using mini_json::Value;
using mini_json::Object;
using mini_json::Array;

namespace minitg {

static std::string extract_detail(const std::string& body, const std::string& fallback) {
    try {
        Value v = Value::parse(body);
        return v.str_or("detail", fallback);
    } catch (...) {
        return fallback;
    }
}

std::map<std::string, std::string> ApiClient::auth_headers() const {
    return {{"Authorization", "Bearer " + session_.token}};
}

bool ApiClient::login(const std::string& user, const std::string& pass, std::string& error) {
    Object o;
    o["login"] = user;
    o["password"] = pass;
    auto r = http_.post("/api/auth", Value(std::move(o)).dump());
    if (!r.ok()) {
        error = extract_detail(r.body, "server unavailable");
        return false;
    }
    Value v = Value::parse(r.body);
    session_.token = v.str_or("token");
    session_.role = v.str_or("role", "user");
    session_.display_name = v.str_or("display_name", user);
    session_.login = user;
    return session_.valid();
}

std::optional<std::vector<ChatInfo>> ApiClient::fetch_chats(std::string& error) {
    auto r = http_.get("/api/chats", auth_headers());
    if (r.status == 401) { error = "сессия истекла — нужен повторный вход"; return std::nullopt; }
    if (!r.ok()) { error = extract_detail(r.body, "не удалось получить чаты"); return std::nullopt; }

    std::vector<ChatInfo> chats;
    for (const auto& c : Value::parse(r.body).at("chats").as_arr()) {
        ChatInfo ci;
        ci.id = c.int_or("id");
        ci.title = c.str_or("title");
        ci.description = c.str_or("description");
        ci.category = c.str_or("category");
        ci.tier = c.str_or("tier");
        ci.sort_order = static_cast<int>(c.int_or("sort_order"));
        const auto& lm = c.at("last_message");
        if (!lm.is_null()) {
            ci.has_last = true;
            ci.last_author = lm.str_or("author");
            ci.last_text = lm.str_or("text");
            ci.last_ts = lm.num_or("ts");
        }
        chats.push_back(std::move(ci));
    }
    return chats;
}

std::optional<std::vector<Message>> ApiClient::fetch_messages(int64_t chat_id, int64_t after_id,
                                                              std::string& error) {
    std::string path = "/api/messages?chat_id=" + std::to_string(chat_id) +
                       "&after_id=" + std::to_string(after_id) + "&limit=200";
    auto r = http_.get(path, auth_headers());
    if (!r.ok()) { error = extract_detail(r.body, "ошибка загрузки сообщений"); return std::nullopt; }

    std::vector<Message> msgs;
    for (const auto& m : Value::parse(r.body).at("messages").as_arr()) {
        Message msg;
        msg.id = m.int_or("id");
        msg.chat_id = m.int_or("chat_id");
        msg.author = m.str_or("author");
        msg.text = m.str_or("text");
        msg.ts = m.num_or("ts");
        msgs.push_back(std::move(msg));
    }
    return msgs;
}

bool ApiClient::send_message(int64_t chat_id, const std::string& text, std::string& error) {
    Object o;
    o["chat_id"] = static_cast<double>(chat_id);
    o["text"] = text;
    auto r = http_.post("/api/messages", Value(std::move(o)).dump(), auth_headers());
    if (!r.ok()) { error = extract_detail(r.body, "не отправлено"); return false; }
    return true;
}

// ---------- Админ ----------

static std::map<std::string, std::string> admin_h(const std::string& key) {
    return {{"X-Admin-Key", key}};
}

bool ApiClient::admin_create_chat(const std::string& title, const std::string& tier,
                                  const std::string& category, std::string& error) {
    Object o;
    o["title"] = title;
    o["tier"] = tier;
    o["category"] = category;
    o["approved"] = true;
    auto r = http_.post("/admin/chats", Value(std::move(o)).dump(), admin_h(admin_key_));
    if (!r.ok()) { error = extract_detail(r.body, "админ-запрос отклонён"); return false; }
    return true;
}

bool ApiClient::admin_approve_chat(int64_t chat_id, bool approved, std::string& error) {
    Object o;
    o["chat_id"] = static_cast<double>(chat_id);
    o["approved"] = approved;
    auto r = http_.post("/admin/chats/approve", Value(std::move(o)).dump(), admin_h(admin_key_));
    if (!r.ok()) { error = extract_detail(r.body, "админ-запрос отклонён"); return false; }
    return true;
}

bool ApiClient::admin_create_user(const std::string& login_, const std::string& pass,
                                  const std::string& role, std::string& error) {
    Object o;
    o["login"] = login_;
    o["password"] = pass;
    o["role"] = role;
    auto r = http_.post("/admin/users", Value(std::move(o)).dump(), admin_h(admin_key_));
    if (!r.ok()) { error = extract_detail(r.body, "админ-запрос отклонён"); return false; }
    return true;
}

bool ApiClient::admin_grant_access(const std::string& login_, int64_t chat_id, std::string& error) {
    Object o;
    o["login"] = login_;
    o["chat_id"] = static_cast<double>(chat_id);
    auto r = http_.post("/admin/access", Value(std::move(o)).dump(), admin_h(admin_key_));
    if (!r.ok()) { error = extract_detail(r.body, "админ-запрос отклонён"); return false; }
    return true;
}

} // namespace minitg
