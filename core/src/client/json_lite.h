#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pf::json {

class Value {
public:
    enum class Type {
        Null,
        Bool,
        Int64,
        Double,
        String,
        Array,
        Object,
    };

    using Array = std::vector<Value>;
    using Object = std::vector<std::pair<std::string, Value>>;

    Value() = default;
    Value(std::nullptr_t) : type_(Type::Null) {}
    Value(bool b) : type_(Type::Bool), bool_val_(b) {}
    Value(int i) : type_(Type::Int64), int_val_(i) {}
    Value(int64_t i) : type_(Type::Int64), int_val_(i) {}
    Value(uint32_t i) : type_(Type::Int64), int_val_(static_cast<int64_t>(i)) {}
    Value(double d) : type_(Type::Double), double_val_(d) {}
    Value(const char *s) : type_(Type::String), str_val_(s != nullptr ? s : "") {}
    Value(std::string s) : type_(Type::String), str_val_(std::move(s)) {}
    Value(std::string_view s) : type_(Type::String), str_val_(s) {}
    Value(Array arr) : type_(Type::Array), arr_val_(std::move(arr)) {}
    Value(Object obj) : type_(Type::Object), obj_val_(std::move(obj)) {}

    static Value make_array() { return Value(Array{}); }
    static Value make_object() { return Value(Object{}); }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_int() const { return type_ == Type::Int64; }
    bool is_double() const { return type_ == Type::Double; }
    bool is_number() const { return type_ == Type::Int64 || type_ == Type::Double; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    bool as_bool(bool def = false) const { return type_ == Type::Bool ? bool_val_ : def; }
    int64_t as_int(int64_t def = 0) const;
    int64_t as_int64(int64_t def = 0) const { return as_int(def); }
    double as_double(double def = 0.0) const;
    const std::string &as_string() const { return str_val_; }
    std::string as_string_or(std::string_view def) const
    {
        return type_ == Type::String ? str_val_ : std::string(def);
    }
    std::string as_scalar_string() const;

    const Array &as_array() const { return arr_val_; }
    Array &as_array_mut() { return arr_val_; }
    const Object &as_object() const { return obj_val_; }
    Object &as_object_mut() { return obj_val_; }

    const Value *find(std::string_view key) const;
    Value *find_mut(std::string_view key);
    bool contains(std::string_view key) const { return find(key) != nullptr; }
    void set(std::string key, Value val);

    std::string get_string(std::string_view key, std::string_view def = "") const;
    bool get_bool(std::string_view key, bool def = false) const;
    int64_t get_int(std::string_view key, int64_t def = 0) const;
    double get_double(std::string_view key, double def = 0.0) const;

private:
    Type type_ = Type::Null;
    bool bool_val_ = false;
    int64_t int_val_ = 0;
    double double_val_ = 0.0;
    std::string str_val_;
    Array arr_val_;
    Object obj_val_;
};

using Array = Value::Array;

struct Object : Value::Object {
    using Value::Object::Object;

    Value &operator[](std::string_view key)
    {
        for (auto &kv : *this) {
            if (kv.first == key) {
                return kv.second;
            }
        }
        this->emplace_back(std::string(key), Value{});
        return this->back().second;
    }
};

std::optional<Value> parse(std::string_view input, size_t max_depth = 64);
inline bool parse(std::string_view input, Value &out, std::string *out_error = nullptr)
{
    auto parsed = parse(input);
    if (!parsed.has_value()) {
        if (out_error != nullptr) {
            *out_error = "invalid JSON payload";
        }
        return false;
    }
    out = std::move(*parsed);
    return true;
}
std::string dump(const Value &value);
inline std::string stringify(const Value &value, bool /*pretty*/ = false)
{
    return dump(value);
}

} // namespace pf::json
