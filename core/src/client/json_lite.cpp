#include "json_lite.h"

#include "utf8_util.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace pf::json {

int64_t Value::as_int(int64_t def) const
{
    if (type_ == Type::Int64) {
        return int_val_;
    }
    if (type_ == Type::Double && std::isfinite(double_val_)) {
        const double min_v = static_cast<double>(std::numeric_limits<int64_t>::min());
        const double max_v = 9223372036854774784.0;
        if (double_val_ >= min_v && double_val_ <= max_v) {
            return static_cast<int64_t>(double_val_);
        }
    }
    return def;
}

double Value::as_double(double def) const
{
    if (type_ == Type::Double) {
        return double_val_;
    }
    if (type_ == Type::Int64) {
        return static_cast<double>(int_val_);
    }
    return def;
}

std::string Value::as_scalar_string() const
{
    switch (type_) {
    case Type::String:
        return str_val_;
    case Type::Int64:
        return std::to_string(int_val_);
    case Type::Double: {
        std::ostringstream oss;
        oss.imbue(std::locale::classic());
        oss << std::setprecision(15) << double_val_;
        return oss.str();
    }
    case Type::Bool:
        return bool_val_ ? "true" : "false";
    default:
        return {};
    }
}

const Value *Value::find(std::string_view key) const
{
    if (type_ != Type::Object) {
        return nullptr;
    }
    for (const auto &kv : obj_val_) {
        if (kv.first == key) {
            return &kv.second;
        }
    }
    return nullptr;
}

Value *Value::find_mut(std::string_view key)
{
    if (type_ != Type::Object) {
        return nullptr;
    }
    for (auto &kv : obj_val_) {
        if (kv.first == key) {
            return &kv.second;
        }
    }
    return nullptr;
}

void Value::set(std::string key, Value val)
{
    if (type_ != Type::Object) {
        type_ = Type::Object;
        obj_val_.clear();
    }
    for (auto &kv : obj_val_) {
        if (kv.first == key) {
            kv.second = std::move(val);
            return;
        }
    }
    obj_val_.emplace_back(std::move(key), std::move(val));
}

std::string Value::get_string(std::string_view key, std::string_view def) const
{
    const Value *v = find(key);
    return (v != nullptr && v->is_string()) ? v->as_string() : std::string(def);
}

bool Value::get_bool(std::string_view key, bool def) const
{
    const Value *v = find(key);
    return (v != nullptr && v->is_bool()) ? v->as_bool(def) : def;
}

int64_t Value::get_int(std::string_view key, int64_t def) const
{
    const Value *v = find(key);
    return (v != nullptr && v->is_number()) ? v->as_int(def) : def;
}

double Value::get_double(std::string_view key, double def) const
{
    const Value *v = find(key);
    return (v != nullptr && v->is_number()) ? v->as_double(def) : def;
}

namespace {

class Parser {
public:
    Parser(std::string_view input, size_t max_depth) : input_(input), max_depth_(max_depth) {}

    std::optional<Value> parse_root()
    {
        skip_ws();
        auto val = parse_value(0);
        if (!val) {
            return std::nullopt;
        }
        skip_ws();
        if (pos_ != input_.size()) {
            return std::nullopt;
        }
        return val;
    }

private:
    void skip_ws()
    {
        while (pos_ < input_.size()) {
            const char c = input_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool consume(char ch)
    {
        if (pos_ < input_.size() && input_[pos_] == ch) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool match_literal(std::string_view lit)
    {
        if (input_.substr(pos_, lit.size()) == lit) {
            pos_ += lit.size();
            return true;
        }
        return false;
    }

    bool parse_hex4(uint32_t &out)
    {
        if (pos_ + 4 > input_.size()) {
            return false;
        }
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = input_[pos_ + static_cast<size_t>(i)];
            uint32_t d = 0;
            if (c >= '0' && c <= '9') {
                d = static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                d = static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                d = static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
            val = (val << 4) | d;
        }
        pos_ += 4;
        out = val;
        return true;
    }

    std::optional<std::string> parse_string()
    {
        if (!consume('"')) {
            return std::nullopt;
        }
        std::string out;
        while (pos_ < input_.size()) {
            const unsigned char ch = static_cast<unsigned char>(input_[pos_++]);
            if (ch == '"') {
                return out;
            }
            if (ch < 0x20) {
                return std::nullopt;
            }
            if (ch != '\\') {
                out.push_back(static_cast<char>(ch));
                continue;
            }
            if (pos_ >= input_.size()) {
                return std::nullopt;
            }
            const char esc = input_[pos_++];
            switch (esc) {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(cp)) {
                    return std::nullopt;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (pos_ + 2 > input_.size() || input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
                        return std::nullopt;
                    }
                    pos_ += 2;
                    uint32_t low = 0;
                    if (!parse_hex4(low) || low < 0xDC00 || low > 0xDFFF) {
                        return std::nullopt;
                    }
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return std::nullopt;
                }
                client::utf8_append_codepoint(out, cp);
                break;
            }
            default:
                return std::nullopt;
            }
        }
        return std::nullopt;
    }

    std::optional<Value> parse_number()
    {
        const size_t start = pos_;
        bool is_float = false;
        if (pos_ < input_.size() && input_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= input_.size()) {
            return std::nullopt;
        }
        if (input_[pos_] == '0') {
            ++pos_;
        } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return std::nullopt;
        }
        if (pos_ < input_.size() && input_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                return std::nullopt;
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                return std::nullopt;
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        }
        const std::string_view token = input_.substr(start, pos_ - start);
        if (!is_float) {
            int64_t ival = 0;
            const char *begin = token.data();
            const char *end = begin + token.size();
            const auto res = std::from_chars(begin, end, ival);
            if (res.ec == std::errc() && res.ptr == end) {
                return Value(ival);
            }
        }
        std::istringstream iss{std::string(token)};
        iss.imbue(std::locale::classic());
        double dval = 0.0;
        iss >> dval;
        if (iss.fail() || !std::isfinite(dval)) {
            return std::nullopt;
        }
        return Value(dval);
    }

    std::optional<Value> parse_array(size_t depth)
    {
        if (depth >= max_depth_) {
            return std::nullopt;
        }
        if (!consume('[')) {
            return std::nullopt;
        }
        Value::Array arr;
        skip_ws();
        if (consume(']')) {
            return Value(std::move(arr));
        }
        while (true) {
            skip_ws();
            auto elem = parse_value(depth + 1);
            if (!elem) {
                return std::nullopt;
            }
            arr.push_back(std::move(*elem));
            skip_ws();
            if (consume(']')) {
                return Value(std::move(arr));
            }
            if (!consume(',')) {
                return std::nullopt;
            }
        }
    }

    std::optional<Value> parse_object(size_t depth)
    {
        if (depth >= max_depth_) {
            return std::nullopt;
        }
        if (!consume('{')) {
            return std::nullopt;
        }
        Value::Object obj;
        skip_ws();
        if (consume('}')) {
            return Value(std::move(obj));
        }
        while (true) {
            skip_ws();
            auto key = parse_string();
            if (!key) {
                return std::nullopt;
            }
            skip_ws();
            if (!consume(':')) {
                return std::nullopt;
            }
            skip_ws();
            auto val = parse_value(depth + 1);
            if (!val) {
                return std::nullopt;
            }
            bool replaced = false;
            for (auto &kv : obj) {
                if (kv.first == *key) {
                    kv.second = std::move(*val);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                obj.emplace_back(std::move(*key), std::move(*val));
            }
            skip_ws();
            if (consume('}')) {
                return Value(std::move(obj));
            }
            if (!consume(',')) {
                return std::nullopt;
            }
        }
    }

    std::optional<Value> parse_value(size_t depth)
    {
        if (pos_ >= input_.size()) {
            return std::nullopt;
        }
        const char c = input_[pos_];
        if (c == '{') {
            return parse_object(depth);
        }
        if (c == '[') {
            return parse_array(depth);
        }
        if (c == '"') {
            auto s = parse_string();
            if (!s) {
                return std::nullopt;
            }
            return Value(std::move(*s));
        }
        if (c == 't') {
            return match_literal("true") ? std::optional<Value>(Value(true)) : std::nullopt;
        }
        if (c == 'f') {
            return match_literal("false") ? std::optional<Value>(Value(false)) : std::nullopt;
        }
        if (c == 'n') {
            return match_literal("null") ? std::optional<Value>(Value(nullptr)) : std::nullopt;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number();
        }
        return std::nullopt;
    }

    std::string_view input_;
    size_t max_depth_;
    size_t pos_ = 0;
};

void append_escaped_string(std::string &out, std::string_view s)
{
    out.push_back('"');
    for (unsigned char ch : s) {
        switch (ch) {
        case '"':
            out.append("\\\"");
            break;
        case '\\':
            out.append("\\\\");
            break;
        case '\b':
            out.append("\\b");
            break;
        case '\f':
            out.append("\\f");
            break;
        case '\n':
            out.append("\\n");
            break;
        case '\r':
            out.append("\\r");
            break;
        case '\t':
            out.append("\\t");
            break;
        default:
            if (ch < 0x20) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                out.append(buf, 6);
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
}

void dump_value(std::string &out, const Value &v)
{
    switch (v.type()) {
    case Value::Type::Null:
        out.append("null");
        break;
    case Value::Type::Bool:
        out.append(v.as_bool() ? "true" : "false");
        break;
    case Value::Type::Int64:
        out.append(std::to_string(v.as_int()));
        break;
    case Value::Type::Double: {
        const double d = v.as_double();
        if (!std::isfinite(d)) {
            out.append("null");
        } else {
            std::ostringstream oss;
            oss.imbue(std::locale::classic());
            oss << std::setprecision(15) << d;
            out.append(oss.str());
        }
        break;
    }
    case Value::Type::String:
        append_escaped_string(out, v.as_string());
        break;
    case Value::Type::Array: {
        out.push_back('[');
        const auto &arr = v.as_array();
        for (size_t i = 0; i < arr.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            dump_value(out, arr[i]);
        }
        out.push_back(']');
        break;
    }
    case Value::Type::Object: {
        out.push_back('{');
        const auto &obj = v.as_object();
        for (size_t i = 0; i < obj.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            append_escaped_string(out, obj[i].first);
            out.push_back(':');
            dump_value(out, obj[i].second);
        }
        out.push_back('}');
        break;
    }
    }
}

} // namespace

std::optional<Value> parse(std::string_view input, size_t max_depth)
{
    // Strip optional UTF-8 BOM if present at start of input.
    if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
        static_cast<unsigned char>(input[1]) == 0xBB && static_cast<unsigned char>(input[2]) == 0xBF) {
        input.remove_prefix(3);
    }
    Parser parser(input, max_depth);
    return parser.parse_root();
}

std::string dump(const Value &value)
{
    std::string out;
    out.reserve(128);
    dump_value(out, value);
    return out;
}

} // namespace pf::json
