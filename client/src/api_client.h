#pragma once
// Высокоуровневый API-клиент MiniTG поверх HttpClient.
#include "common.h"
#include "http_client.h"
#include <optional>

namespace minitg {

class ApiClient {
public:
    ApiClient(std::string base_url, std::string admin_key = "")
        : http_(std::move(base_url)), admin_key_(std::move(admin_key)) {}

    // --- Клиентские методы ---
    bool login(const std::string& user, const std::string& pass, std::string& error);
    std::optional<std::vector<ChatInfo>> fetch_chats(std::string& error);
    std::optional<std::vector<Message>>  fetch_messages(int64_t chat_id, int64_t after_id,
                                                        std::string& error);
    bool send_message(int64_t chat_id, const std::string& text, std::string& error);

    // --- Административные методы (X-Admin-Key) ---
    bool admin_create_chat(const std::string& title, const std::string& tier,
                           const std::string& category, std::string& error);
    bool admin_approve_chat(int64_t chat_id, bool approved, std::string& error);
    bool admin_create_user(const std::string& login_, const std::string& pass,
                           const std::string& role, std::string& error);
    bool admin_grant_access(const std::string& login_, int64_t chat_id, std::string& error);

    const Session& session() const { return session_; }
    Session& session() { return session_; }

private:
    std::map<std::string, std::string> auth_headers() const;

    HttpClient http_;
    std::string admin_key_;
    Session session_;
};

} // namespace minitg
