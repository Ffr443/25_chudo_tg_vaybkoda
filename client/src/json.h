#pragma once
// Минималистичный JSON (парсер + запись). Достаточно для протокола MiniTG.
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <variant>
#include <stdexcept>

namespace mini_json {

class Value;
using Object = std::map<std::string, Value>;
using Array  = std::vector<Value>;

class Value {
public:
    using Storage = std::variant<std::nullptr_t, bool, double, std::string, Array, Object>;

    Value() : v_(nullptr) {}
    Value(std::nullptr_t) : v_(nullptr) {}
    Value(bool b) : v_(b) {}
    Value(double d) : v_(d) {}
    Value(int i) : v_(static_cast<double>(i)) {}
    Value(int64_t i) : v_(static_cast<double>(i)) {}
    Value(const char* s) : v_(std::string(s)) {}
    Value(std::string s) : v_(std::move(s)) {}
    Value(Array a) : v_(std::move(a)) {}
    Value(Object o) : v_(std::move(o)) {}

    bool is_null()   const { return std::holds_alternative<std::nullptr_t>(v_); }
    bool is_bool()   const { return std::holds_alternative<bool>(v_); }
    bool is_num()    const { return std::holds_alternative<double>(v_); }
    bool is_str()    const { return std::holds_alternative<std::string>(v_); }
    bool is_arr()    const { return std::holds_alternative<Array>(v_); }
    bool is_obj()    const { return std::holds_alternative<Object>(v_); }

    bool        as_bool() const { return std::get<bool>(v_); }
    double      as_num()  const { return std::get<double>(v_); }
    int64_t     as_int()  const { return static_cast<int64_t>(std::get<double>(v_)); }
    const std::string& as_str() const { return std::get<std::string>(v_); }
    const Array&  as_arr() const { return std::get<Array>(v_); }
    const Object& as_obj() const { return std::get<Object>(v_); }

    // Безопасные геттеры для объектов: значение по ключу или nullptr-Value.
    const Value& at(const std::string& key) const {
        static Value null_value;
        if (!is_obj()) return null_value;
        auto it = std::get<Object>(v_).find(key);
        return it == std::get<Object>(v_).end() ? null_value : it->second;
    }
    // Значение строки по ключу с дефолтом.
    std::string str_or(const std::string& key, const std::string& def = "") const {
        const auto& v = at(key);
        return v.is_str() ? v.as_str() : def;
    }
    int64_t int_or(const std::string& key, int64_t def = 0) const {
        const auto& v = at(key);
        return v.is_num() ? v.as_int() : def;
    }
    double num_or(const std::string& key, double def = 0) const {
        const auto& v = at(key);
        return v.is_num() ? v.as_num() : def;
    }

    std::string dump() const;
    static Value parse(const std::string& text);

private:
    Storage v_;
    void dump_to(std::string& out) const;
};

} // namespace mini_json
