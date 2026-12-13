#include "json.h"
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace mini_json {

// ---------------- Запись ----------------

static void escape_into(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c)); // печатные и UTF-8 — как есть
                }
        }
    }
    out.push_back('"');
}

void Value::dump_to(std::string& out) const {
    if (is_null()) { out += "null"; return; }
    if (is_bool()) { out += as_bool() ? "true" : "false"; return; }
    if (is_num()) {
        double d = as_num();
        if (d == std::floor(d) && std::fabs(d) < 1e15) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(d));
            out += buf;
        } else {
            char buf[40];
            std::snprintf(buf, sizeof buf, "%.10g", d);
            out += buf;
        }
        return;
    }
    if (is_str()) { escape_into(out, as_str()); return; }
    if (is_arr()) {
        out.push_back('[');
        bool first = true;
        for (const auto& e : as_arr()) {
            if (!first) out.push_back(',');
            first = false;
            e.dump_to(out);
        }
        out.push_back(']');
        return;
    }
    if (is_obj()) {
        out.push_back('{');
        bool first = true;
        for (const auto& [k, v] : as_obj()) {
            if (!first) out.push_back(',');
            first = false;
            escape_into(out, k);
            out.push_back(':');
            v.dump_to(out);
        }
        out.push_back('}');
        return;
    }
}

std::string Value::dump() const {
    std::string out;
    dump_to(out);
    return out;
}

// ---------------- Парсер ----------------

namespace {

struct Parser {
    const std::string& s;
    size_t i = 0;

    explicit Parser(const std::string& text) : s(text) {}

    [[noreturn]] static void fail(const std::string& msg) {
        throw std::runtime_error("json parse error: " + msg);
    }

    void skip_ws() {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    }

    char peek() { skip_ws(); return i < s.size() ? s[i] : '\0'; }

    void expect(char c) {
        skip_ws();
        if (i >= s.size() || s[i] != c) fail(std::string("expected '") + c + "'");
        ++i;
    }

    bool lit(const char* word) {
        size_t n = std::strlen(word);
        if (s.compare(i, n, word) == 0) { i += n; return true; }
        return false;
    }

    Value parse_value() {
        skip_ws();
        if (i >= s.size()) fail("unexpected end");
        char c = s[i];
        if (c == '{') return parse_object();
        if (c == '[') return parse_array();
        if (c == '"') return Value(parse_string());
        if (lit("true"))  return Value(true);
        if (lit("false")) return Value(false);
        if (lit("null"))  return Value(nullptr);
        return parse_number();
    }

    std::string parse_string() {
        expect('"');
        std::string out;
        while (i < s.size()) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == '"') { ++i; return out; }
            if (c >= 0x80) {
                // Многобайтовый UTF-8: копируем целиком, не трогая continuation-байты.
                size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
                if (i + len > s.size()) fail("truncated utf-8");
                bool ok = true;
                for (size_t k = 1; k < len; ++k)
                    if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) { ok = false; break; }
                if (!ok) fail("bad utf-8 sequence");
                out.append(s, i, len);
                i += len;
                continue;
            }
            ++i;
            if (c != '\\') { out.push_back(static_cast<char>(c)); continue; }
            if (i >= s.size()) fail("bad escape");
            char e = s[i++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u': {
                    if (i + 4 > s.size()) fail("bad \\u");
                    unsigned cp = std::stoul(s.substr(i, 4), nullptr, 16);
                    i += 4;
                    // Суррогатная пара
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() &&
                        s[i] == '\\' && s[i+1] == 'u') {
                        unsigned lo = std::stoul(s.substr(i + 2, 4), nullptr, 16);
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        i += 6;
                    }
                    // Кодирование UTF-8
                    if (cp < 0x80) out.push_back(static_cast<char>(cp));
                    else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: fail("unknown escape");
            }
        }
        fail("unterminated string");
    }

    Value parse_number() {
        size_t start = i;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
        while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) ||
               s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '-' || s[i] == '+')) ++i;
        if (start == i) fail("invalid value");
        try {
            return Value(std::stod(s.substr(start, i - start)));
        } catch (...) { fail("invalid number"); }
    }

    Value parse_array() {
        expect('[');
        Array arr;
        if (peek() == ']') { ++i; return Value(std::move(arr)); }
        while (true) {
            arr.push_back(parse_value());
            char c = peek();
            if (c == ',') { ++i; continue; }
            if (c == ']') { ++i; break; }
            fail("expected ',' or ']'");
        }
        return Value(std::move(arr));
    }

    Value parse_object() {
        expect('{');
        Object obj;
        if (peek() == '}') { ++i; return Value(std::move(obj)); }
        while (true) {
            skip_ws();
            std::string key = parse_string();
            expect(':');
            obj.emplace(std::move(key), parse_value());
            char c = peek();
            if (c == ',') { ++i; continue; }
            if (c == '}') { ++i; break; }
            fail("expected ',' or '}'");
        }
        return Value(std::move(obj));
    }
};

} // namespace

Value Value::parse(const std::string& text) {
    Parser p(text);
    Value v = p.parse_value();
    return v;
}

} // namespace mini_json
