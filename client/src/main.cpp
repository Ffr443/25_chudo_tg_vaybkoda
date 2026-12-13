// Мини-клиент сети Telegram (кроссплатформенный TUI).
// Версии: обычная (user) и административная — список чатов определяет сервер
// по ролям и флагам approved/tier, поэтому один и тот же бинарник подстраивается
// под роль аккаунта. Админ-дополнения доступны при наличии ADMIN_KEY.
#include "api_client.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
static void setup_console() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
}
// На Windows iostream конвертирует вывод через CP консоли, что ломает UTF-8
// из JSON. Пишем сырые байты напрямую в консоль.
static std::string g_buf;
struct RawSink : std::streambuf {
    int overflow(int c) override {
        if (c != EOF) g_buf.push_back(static_cast<char>(c));
        return c;
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        g_buf.append(s, static_cast<size_t>(n));
        return n;
    }
    int sync() override { flush_raw(); return 0; }
    static void flush_raw() {
        if (g_buf.empty()) return;
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD w = 0;
        WriteFile(h, g_buf.data(), static_cast<DWORD>(g_buf.size()), &w, nullptr);
        g_buf.clear();
    }
};
static RawSink g_sink;
static std::ostream raw_cout(&g_sink);
#define OUT_STREAM raw_cout
static inline void flush_out() { RawSink::flush_raw(); }
#else
static void setup_console() {}
#define OUT_STREAM std::cout
static inline void flush_out() { std::cout.flush(); }
#endif

using namespace minitg;

static std::atomic<bool> g_stop{false};
static void on_sigint(int) { g_stop = true; }

static std::string fmt_time(double ts) {
    std::time_t t = static_cast<std::time_t>(ts);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[16];
    std::strftime(buf, sizeof buf, "%H:%M", &tm);
    return buf;
}

// Фоновый поллер: каждые 2 секунды тянет новые сообщения по всем чатам
// (аналог SSE /api/stream без зависимости от long-poll транспорта).
// last_ids — снимок на вход: поллер ведёт СОБСТВЕННУЮ карту последних id,
// иначе он гоняется с главным потоком за общую map (data race -> UB/битые
// ответы). Дубликаты при пересечении нестрашны: выводим только id > нашего.
static void poller(ApiClient& api, std::vector<ChatInfo> chats,
                   std::mutex& out_mtx,
                   bool& have_selection, int64_t& selected_chat) {
    std::map<int64_t, int64_t> seen; // chat_id -> max показанный id
    while (!g_stop) {
        for (int i = 0; i < 20 && !g_stop; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (g_stop) break;
        for (const auto& c : chats) {
            if (g_stop) break;
            std::string err;
            int64_t after = seen.count(c.id) ? seen[c.id] : 0;
            auto msgs = api.fetch_messages(c.id, after, err);
            if (!msgs) continue;
            bool is_open;
            {
                // Единственное общее состояние с main — флаг выбора; читаем
                // под мьютексом вывода (main держит его при изменении выбора).
                std::lock_guard<std::mutex> lk(out_mtx);
                is_open = have_selection && selected_chat == c.id;
            }
            for (const auto& m : *msgs) {
                if (m.id <= seen[c.id]) continue;
                seen[c.id] = m.id;
                std::lock_guard<std::mutex> lk(out_mtx);
                if (is_open)
                    OUT_STREAM << "\n[" << fmt_time(m.ts) << "] " << m.author
                               << ": " << m.text << "\n";
                else
                    OUT_STREAM << "\n* Новый сигнал в \"" << c.title << "\"\n";
                flush_out();
            }
        }
    }
}

int main(int argc, char** argv) {
    setup_console();
    std::signal(SIGINT, on_sigint);

    std::string base = argc > 1 ? argv[1] : "http://127.0.0.1:8000";
    std::string admin_key = argc > 2 ? argv[2] : ""; // опционально для админ-версии

    ApiClient api(base, admin_key);

#ifdef _WIN32
    // На Windows pipe через CreatePipe возвращает сырые байты UTF-8 из curl.exe —
    // выводим их напрямую (консоль в CP_UTF8 после setup_console()).
    UINT out_cp = GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);
    auto restore_cp = [&]{ SetConsoleOutputCP(out_cp); };
#else
    auto restore_cp = []{};
#endif

    OUT_STREAM << "=== MiniTG клиент ===\nСервер: " << base << "\n";
    std::string login_, pass_, err;
    OUT_STREAM << "Логин: ";
    if (!std::getline(std::cin, login_)) return 1;
    OUT_STREAM << "Пароль: ";
    if (!std::getline(std::cin, pass_)) return 1;

    if (!api.login(login_, pass_, err)) {
        std::cerr << "Вход не выполнен: " << err << "\n";
        return 1;
    }
    const bool is_admin = api.session().role == "admin";
    OUT_STREAM << "Вошли как " << api.session().display_name
              << " [" << (is_admin ? "АДМИН-версия" : "обычная версия") << "]\n";

    auto chats_opt = api.fetch_chats(err);
    if (!chats_opt) { std::cerr << err << "\n"; return 1; }
    std::vector<ChatInfo> chats = *chats_opt;
    OUT_STREAM << "Утверждённых чатов: " << chats.size() << "\n";
    for (size_t i = 0; i < chats.size(); ++i)
        OUT_STREAM << "  " << (i + 1) << ". " << chats[i].title
                  << (chats[i].tier == "admin" ? " [админ]" : "") << "\n";

    std::mutex out_mtx; // защищает консольный вывод + выбор чата
    bool have_selection = false;
    int64_t selected_chat = 0;

    // Поллер запускаем ПОСЛЕ первого открытия чата (см. команду выбора):
    // иначе он с самого начала выводит новые сообщения и печатает подсказку
    // "> " вразнобой с getline-циклом. До этого момента история обновляется
    // вручную/при открытии чата.
    std::thread th;
    bool poller_started = false;

    std::string line;
    // Пока поллер не запущен — печатаем приглашение сами. После запуска
    // потока — только под out_mtx, иначе вывод поллера и "> " перемешиваются.
    auto show_prompt = [&]() {
        if (poller_started) {
            std::lock_guard<std::mutex> lk(out_mtx);
            OUT_STREAM << "> "; flush_out();
        } else {
            OUT_STREAM << "> "; flush_out();
        }
    };
    OUT_STREAM << "\nКоманды: <номер> — открыть чат, s <текст> — отправить,"
                  " r — обновить список чатов";
    if (is_admin && !admin_key.empty())
        OUT_STREAM << ", ac <название> — создать чат, ap <id> 0/1 — утвердить/запретить,"
                      " au <login> <pass> <role> — создать юзера, ag <login> <chat_id> — доступ";
    OUT_STREAM << ", q — выход\n\n";
    show_prompt();
    while (!g_stop && std::getline(std::cin, line)) {
        if (line.empty()) { show_prompt(); continue; }
        if (line == "q" || line == "quit") break;

        if (line == "r") {
            std::lock_guard<std::mutex> lk(out_mtx);
            auto c2 = api.fetch_chats(err);
            if (c2) {
                chats = *c2;
                OUT_STREAM << "Чатов: " << chats.size() << "\n";
                for (size_t i = 0; i < chats.size(); ++i)
                    OUT_STREAM << "  " << (i + 1) << ". " << chats[i].title << "\n";
            } else std::cerr << err << "\n";
            show_prompt();
            continue;
        }

        // Админ-команды
        if (is_admin && !admin_key.empty()) {
            if (line.rfind("ac ", 0) == 0) {
                std::string title = line.substr(3);
                OUT_STREAM << (api.admin_create_chat(title, "standard", "general", err)
                              ? "Чат создан (утверждён).\n" : ("Ошибка: " + err + "\n"));
                continue;
            }
            if (line.rfind("ap ", 0) == 0) {
                std::istringstream iss(line.substr(3));
                long long id; int flag; iss >> id >> flag;
                OUT_STREAM << (api.admin_approve_chat(id, flag != 0, err)
                              ? "Ок.\n" : ("Ошибка: " + err + "\n"));
                continue;
            }
            if (line.rfind("au ", 0) == 0) {
                std::istringstream iss(line.substr(3));
                std::string l, p, role = "user"; iss >> l >> p >> role;
                OUT_STREAM << (api.admin_create_user(l, p, role, err)
                              ? "Пользователь создан.\n" : ("Ошибка: " + err + "\n"));
                continue;
            }
            if (line.rfind("ag ", 0) == 0) {
                std::istringstream iss(line.substr(3));
                std::string l; long long cid; iss >> l >> cid;
                OUT_STREAM << (api.admin_grant_access(l, cid, err)
                              ? "Доступ выдан.\n" : ("Ошибка: " + err + "\n"));
                continue;
            }
        }

        if (line.rfind("s ", 0) == 0) {
            if (!have_selection) { std::cerr << "Сначала откройте чат (номер).\n"; continue; }
            std::string text = line.substr(2);
            std::lock_guard<std::mutex> lk(out_mtx);
            if (!api.send_message(selected_chat, text, err))
                std::cerr << "Не отправлено: " << err << "\n";
            continue;
        }

        try {
            size_t idx = std::stoul(line) - 1;
            if (idx >= chats.size()) { std::cerr << "Нет такого чата.\n"; continue; }
            {
                std::lock_guard<std::mutex> lk(out_mtx);
                selected_chat = chats[idx].id;
                have_selection = true;
                OUT_STREAM << "--- " << chats[idx].title << " ---\n";
                auto msgs = api.fetch_messages(selected_chat, 0, err);
                if (msgs) {
                    for (const auto& m : *msgs)
                        OUT_STREAM << "[" << fmt_time(m.ts) << "] " << m.author
                                  << ": " << m.text << "\n";
                } else std::cerr << err << "\n";
            }
            if (!poller_started) {
                poller_started = true;
                th = std::thread(poller, std::ref(api), chats, std::ref(out_mtx),
                                 std::ref(have_selection), std::ref(selected_chat));
            }
        } catch (...) {
            std::cerr << "Неизвестная команда.\n";
        }
    }

    g_stop = true;
    if (th.joinable()) th.join();
    OUT_STREAM << "Пока!\n";
    return 0;
}
