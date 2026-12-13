#include "http_client.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <vector>

#if defined(MINITG_HAVE_CURL) || (defined(__has_include) && __has_include(<curl/curl.h>))
#include <curl/curl.h>
#define MINITG_HAS_CURL_HDR 1
#endif

#ifndef _WIN32
#include <unistd.h>
#include <poll.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <csignal>
#endif

namespace minitg {

// Разделить ответ curl ("-w \n%{http_code}") на тело и HTTP-статус.
static void split_status(HttpResponse& res, const std::string& raw) {
    size_t nl = raw.find_last_of('\n');
    if (nl != std::string::npos) {
        // Статус может идти с \r (curl -w "\r\n%{http_code}" или CRLF-перенос):
        // обрезаем хвостовые пробельные символы перед разбором числа.
        std::string tail = raw.substr(nl + 1);
        while (!tail.empty() && (tail.back() == '\r' || tail.back() == ' '))
            tail.pop_back();
        try { res.status = std::stol(tail); } catch (...) {}
        // Если тело само кончалось переводом строки (JSON с \n), find_last_of
        // нашёл НЕ статусную строку: проверяем, что хвост — число.
        bool numeric = !tail.empty();
        for (char ch : tail) if (ch < '0' || ch > '9') { numeric = false; break; }
        if (numeric) res.body = raw.substr(0, nl);
        else res.body = raw;
    } else {
        res.body = raw;
    }
}

#ifdef _WIN32
#include <windows.h>

// Запуск curl.exe напрямую через CreateProcessA (без cmd.exe / шелла).
static HttpResponse run_curl_win(const std::string& method, const std::string& url,
                                 const std::string& body,
                                 const std::map<std::string, std::string>& headers) {
    HttpResponse res;

    // Аргументы в одну командную строку Windows; значения заголовков — токены
    // протокола (без пробелов/кавычек), URL экранирован кавычками.
    std::string cmd = "curl.exe -s -X " + method + " -w \"\\n%{http_code}\"";
    for (const auto& [k, v] : headers)
        cmd += " -H \"" + k + ": " + v + "\"";
    std::string tmp_path;
    if (!body.empty()) {
        // Уникальное имя: два параллельных запроса не должны перезаписывать
        // общий временный файл.
        char tmp[MAX_PATH];
        GetTempPathA(MAX_PATH, tmp);
        char uniq[MAX_PATH];
        if (GetTempFileNameA(tmp, "mtg", 0, uniq))
            tmp_path = uniq;
        else
            tmp_path = std::string(tmp) + "minitg_body_" +
                       std::to_string(GetTickCount64()) + ".json";
        FILE* f = fopen(tmp_path.c_str(), "wb");
        if (f) { fwrite(body.data(), 1, body.size(), f); fclose(f); }
        cmd += " --data-binary @\"" + tmp_path + "\" -H \"Content-Type: application/json\"";
    }
    cmd += " \"" + url + "\"";

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hOutR = nullptr, hOutW = nullptr;
    if (!CreatePipe(&hOutR, &hOutW, &sa, 0)) return res;
    SetHandleInformation(hOutR, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.hStdOutput = hOutW;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.dwFlags = STARTF_USESTDHANDLES;
    PROCESS_INFORMATION pi{};

    std::vector<char> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back('\0');

    if (CreateProcessA(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(hOutW);
        std::string out;
        char buf[4096];
        DWORD rd = 0;
        // Читать нужно ПОКА ReadFile возвращает TRUE: FALSE может быть
        // временной ошибкой, а не концом ответа. Прерывание по !ok без
        // этого давало обрезанное тело и битую кириллицу.
        while (ReadFile(hOutR, buf, sizeof(buf), &rd, nullptr)) {
            if (rd == 0) break;
            out.append(buf, rd);
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        // Процесс завершился, но в буфере pipe могли остаться байты —
        // вычитаем остаток до пустого чтения / разрыва канала.
        while (PeekNamedPipe(hOutR, nullptr, 0, nullptr, &rd, nullptr) && rd > 0) {
            if (ReadFile(hOutR, buf, sizeof(buf), &rd, nullptr) && rd > 0)
                out.append(buf, rd);
            else
                break;
        }
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        CloseHandle(hOutR);
        split_status(res, out);
    } else {
        CloseHandle(hOutR);
        CloseHandle(hOutW);
    }
    if (!tmp_path.empty()) remove(tmp_path.c_str());
    return res;
}

#else // POSIX

// Реализация через fork/exec curl с передачей тела через pipe (без шелла,
// безопасно для любых символов UTF-8 в тексте сообщений).
static HttpResponse run_curl_posix(const std::string& method, const std::string& url,
                                   const std::string& body,
                                   const std::map<std::string, std::string>& headers) {
    HttpResponse res;

    int in_pipe[2], out_pipe[2];
    if (pipe(in_pipe) != 0) return res;
    if (pipe(out_pipe) != 0) { close(in_pipe[0]); close(in_pipe[1]); return res; }

    pid_t pid = fork();
    if (pid < 0) return res;

    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        int devnull = open("/dev/null", O_WRONLY);
        dup2(devnull, STDERR_FILENO);
        close(devnull);

        std::vector<std::string> args = {"curl", "-sS", "--raw", "-X", method,
                                         "-w", "\n%{http_code}"};
        for (const auto& [k, v] : headers) {
            args.push_back("-H");
            args.push_back(k + ":" + v);
        }
        if (!body.empty()) {
            args.push_back("--data-binary");
            args.push_back("@-");
            args.push_back("-H");
            args.push_back("Content-Type:application/json");
        }
        args.push_back(url);

        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp("curl", argv.data());
        _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);

    signal(SIGPIPE, SIG_IGN);
    if (!body.empty()) {
        size_t pos = 0;
        while (pos < body.size()) {
            ssize_t n = write(in_pipe[1], body.data() + pos, body.size() - pos);
            if (n <= 0) break;
            pos += static_cast<size_t>(n);
        }
    }
    close(in_pipe[1]);

    // Сначала закрываем вход и дожидаемся завершения curl: параллельные
    // запросы из нескольких потоков при активном чтении/записи в один
    // момент времени исключаются, гонки с SIGPIPE между потоками нет.
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}

    std::string out;
    char buf[4096];
    // Читаем до EOF. Ошибки EINTR/EAGAIN — продолжение ожидания (poll),
    // а не конец ответа; иначе обрыв pipe даёт битую кириллицу в теле.
    while (true) {
        struct pollfd pfd{out_pipe[0], POLLIN, 0};
        int pr = poll(&pfd, 1, 30000);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) break; // таймаут: данные не приходят
        ssize_t n = read(out_pipe[0], buf, sizeof(buf));
        if (n > 0) { out.append(buf, static_cast<size_t>(n)); continue; }
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        break; // n == 0 -> EOF
    }
    close(out_pipe[0]);

    split_status(res, out);
    return res;
}
#endif

#if defined(MINITG_HAVE_CURL) || (defined(__has_include) && __has_include(<curl/curl.h>))
#define MINITG_CURL_AVAILABLE 1
static size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

static HttpResponse via_libcurl(const std::string& base, const std::string& method,
                                const std::string& path, const std::string& body,
                                const std::map<std::string, std::string>& headers) {
    HttpResponse res;
    CURL* curl = curl_easy_init();
    if (!curl) return res;
    std::string url = base + path;
    struct curl_slist* hdrs = nullptr;
    for (const auto& [k, v] : headers) {
        std::string h = k + ": " + v;
        hdrs = curl_slist_append(hdrs, h.c_str());
    }
    if (!body.empty())
        hdrs = curl_slist_append(hdrs, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    if (!body.empty()) curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    if (hdrs) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

    CURLcode rc = curl_easy_perform(curl);
    if (rc == CURLE_OK)
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status);
    if (hdrs) curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return res;
}
#else
#define MINITG_CURL_AVAILABLE 0
#endif

HttpResponse HttpClient::request(const std::string& method, const std::string& path,
                                 const std::string& body,
                                 const std::map<std::string, std::string>& headers) const {
#ifdef MINITG_HAVE_CURL
    return via_libcurl(base_, method, path, body, headers);
#else
    // Основной путь — fork/exec curl с телом через pipe (без шелла).
#ifdef _WIN32
    return run_curl_win(method, base_ + path, body, headers);
#else
    return run_curl_posix(method, base_ + path, body, headers);
#endif
#endif
}

} // namespace minitg
