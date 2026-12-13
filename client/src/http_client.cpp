#include "http_client.h"

#include <array>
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
        try { res.status = std::stol(raw.substr(nl + 1)); } catch (...) {}
        res.body = raw.substr(0, nl);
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
        char tmp[MAX_PATH];
        GetTempPathA(MAX_PATH, tmp);
        tmp_path = std::string(tmp) + "minitg_body.json";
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
        DWORD read = 0;
        while (ReadFile(hOutR, buf, sizeof(buf), &read, nullptr) && read > 0)
            out.append(buf, read);
        WaitForSingleObject(pi.hProcess, INFINITE);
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

    std::string out;
    char buf[4096];
    while (true) {
        struct pollfd pfd{out_pipe[0], POLLIN, 0};
        poll(&pfd, 1, 15000);
        ssize_t n = read(out_pipe[0], buf, sizeof(buf));
        if (n > 0) out.append(buf, static_cast<size_t>(n));
        else break;
    }
    close(out_pipe[0]);
    int st = 0;
    waitpid(pid, &st, 0);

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
