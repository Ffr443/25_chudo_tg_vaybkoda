#pragma once
// HTTP-транспорт. Реализация через libcurl (если собрана с MINITG_HAVE_CURL),
// иначе — через системную команду curl (работает на Windows/Linux/macOS,
// если curl доступен в PATH). Для продакшена подключайте libcurl/cpr/Boost.Beast.
#include <string>
#include <map>
#include <optional>

namespace minitg {

struct HttpResponse {
    long status = 0;
    std::string body;
    bool ok() const { return status >= 200 && status < 300; }
};

class HttpClient {
public:
    explicit HttpClient(std::string base_url) : base_(std::move(base_url)) {}

    // method: "GET" | "POST" | "DELETE". headers — дополнительные заголовки.
    HttpResponse request(const std::string& method,
                         const std::string& path,
                         const std::string& body = "",
                         const std::map<std::string, std::string>& headers = {}) const;

    HttpResponse get(const std::string& path,
                     const std::map<std::string, std::string>& h = {}) const {
        return request("GET", path, "", h);
    }
    HttpResponse post(const std::string& path, const std::string& body,
                      const std::map<std::string, std::string>& h = {}) const {
        return request("POST", path, body, h);
    }

    const std::string& base() const { return base_; }

private:
    std::string base_; // например http://192.168.1.10:8000
};

} // namespace minitg
