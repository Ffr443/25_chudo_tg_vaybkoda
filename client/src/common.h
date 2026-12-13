#pragma once
// Мини-клиент сети Telegram: базовые типы и структура данных.
#include <string>
#include <vector>
#include <cstdint>

namespace minitg {

struct ChatInfo {
    int64_t id = 0;
    std::string title;
    std::string description;
    std::string category;
    std::string tier;        // "standard" | "admin"
    int sort_order = 0;
    bool has_last = false;
    std::string last_author;
    std::string last_text;
    double last_ts = 0;
};

struct Message {
    int64_t id = 0;
    int64_t chat_id = 0;
    std::string author;
    std::string text;
    double ts = 0;
};

struct Session {
    std::string token;       // Bearer-токен от сервера
    std::string login;
    std::string role;        // "user" | "admin"
    std::string display_name;
    bool valid() const { return !token.empty(); }
};

} // namespace minitg
