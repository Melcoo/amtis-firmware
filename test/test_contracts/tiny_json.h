#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tinyjson {

class Value {
public:
    enum class Kind { Null, Boolean, Integer, String, Array, Object };

    Kind kind = Kind::Null;
    bool bool_value = false;
    std::int64_t int_value = 0;
    std::string str_value;
    std::vector<Value> arr_value;
    std::vector<std::pair<std::string, Value>> obj_value;

    const Value* find(const std::string& key) const {
        for (const std::pair<std::string, Value>& entry : obj_value) {
            if (entry.first == key) {
                return &entry.second;
            }
        }
        return nullptr;
    }

    bool as_bool() const {
        expect(Kind::Boolean, "boolean");
        return bool_value;
    }

    std::int64_t as_int() const {
        expect(Kind::Integer, "integer");
        return int_value;
    }

    const std::string& as_string() const {
        expect(Kind::String, "string");
        return str_value;
    }

    const std::vector<Value>& as_array() const {
        expect(Kind::Array, "array");
        return arr_value;
    }

    const std::vector<std::pair<std::string, Value>>& as_object() const {
        expect(Kind::Object, "object");
        return obj_value;
    }

private:
    void expect(Kind wanted, const char* label) const {
        if (kind != wanted) {
            throw std::runtime_error(std::string("tinyjson: expected ") + label);
        }
    }
};

class Parser {
public:
    explicit Parser(const std::string& text) : src(text), pos(0) {}

    Value parse() {
        skip_ws();
        Value result = parse_value();
        skip_ws();
        if (pos != src.size()) {
            fail("trailing characters after JSON value");
        }
        return result;
    }

private:
    const std::string& src;
    std::size_t pos;

    [[noreturn]] void fail(const char* msg) const {
        throw std::runtime_error(std::string("tinyjson: ") + msg +
                                 " at offset " + std::to_string(pos));
    }

    char peek() const {
        if (pos >= src.size()) {
            fail("unexpected end of input");
        }
        return src[pos];
    }

    void skip_ws() {
        while (pos < src.size()) {
            const char c = src[pos];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos;
            } else {
                break;
            }
        }
    }

    bool consume(const char* literal) {
        const std::size_t n = std::char_traits<char>::length(literal);
        if (src.compare(pos, n, literal) == 0) {
            pos += n;
            return true;
        }
        return false;
    }

    Value parse_value() {
        const char c = peek();
        if (c == '{') {
            return parse_object();
        }
        if (c == '[') {
            return parse_array();
        }
        if (c == '"') {
            Value v;
            v.kind = Value::Kind::String;
            v.str_value = parse_string();
            return v;
        }
        if (c == 't') {
            if (!consume("true")) {
                fail("invalid literal");
            }
            Value v;
            v.kind = Value::Kind::Boolean;
            v.bool_value = true;
            return v;
        }
        if (c == 'f') {
            if (!consume("false")) {
                fail("invalid literal");
            }
            Value v;
            v.kind = Value::Kind::Boolean;
            v.bool_value = false;
            return v;
        }
        if (c == 'n') {
            if (!consume("null")) {
                fail("invalid literal");
            }
            Value v;
            v.kind = Value::Kind::Null;
            return v;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number();
        }
        fail("unexpected character");
    }

    Value parse_number() {
        const std::size_t start = pos;
        if (peek() == '-') {
            ++pos;
        }
        if (pos >= src.size() || src[pos] < '0' || src[pos] > '9') {
            fail("expected digit in number");
        }
        while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9') {
            ++pos;
        }
        if (pos < src.size() &&
            (src[pos] == '.' || src[pos] == 'e' || src[pos] == 'E')) {
            fail("floating point numbers are not supported");
        }
        const std::string token = src.substr(start, pos - start);
        errno = 0;
        const long long parsed = std::strtoll(token.c_str(), nullptr, 10);
        if (errno == ERANGE) {
            fail("integer out of range");
        }
        Value v;
        v.kind = Value::Kind::Integer;
        v.int_value = static_cast<std::int64_t>(parsed);
        return v;
    }

    std::uint32_t parse_hex4() {
        if (pos + 4u > src.size()) {
            fail("truncated \\u escape");
        }
        std::uint32_t cp = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = src[pos];
            ++pos;
            std::uint32_t digit = 0;
            if (h >= '0' && h <= '9') {
                digit = static_cast<std::uint32_t>(h - '0');
            } else if (h >= 'a' && h <= 'f') {
                digit = static_cast<std::uint32_t>(h - 'a') + 10u;
            } else if (h >= 'A' && h <= 'F') {
                digit = static_cast<std::uint32_t>(h - 'A') + 10u;
            } else {
                fail("invalid hex digit in \\u escape");
            }
            cp = (cp << 4) | digit;
        }
        return cp;
    }

    static void append_utf8(std::string& out, std::uint32_t cp) {
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    std::string parse_string() {
        if (peek() != '"') {
            fail("expected opening quote");
        }
        ++pos;
        std::string out;
        while (true) {
            if (pos >= src.size()) {
                fail("unterminated string");
            }
            const char c = src[pos];
            ++pos;
            if (c == '"') {
                return out;
            }
            if (c != '\\') {
                if (static_cast<unsigned char>(c) < 0x20u) {
                    fail("raw control character in string");
                }
                out.push_back(c);
                continue;
            }
            if (pos >= src.size()) {
                fail("unterminated escape sequence");
            }
            const char esc = src[pos];
            ++pos;
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    std::uint32_t cp = parse_hex4();
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos + 1u < src.size() && src[pos] == '\\' &&
                            src[pos + 1u] == 'u') {
                            pos += 2u;
                            const std::uint32_t low = parse_hex4();
                            if (low < 0xDC00u || low > 0xDFFFu) {
                                fail("invalid low surrogate");
                            }
                            cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                        } else {
                            fail("missing low surrogate");
                        }
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        fail("unexpected low surrogate");
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: fail("invalid escape sequence");
            }
        }
    }

    Value parse_object() {
        ++pos;
        Value v;
        v.kind = Value::Kind::Object;
        skip_ws();
        if (peek() == '}') {
            ++pos;
            return v;
        }
        while (true) {
            skip_ws();
            std::string key = parse_string();
            skip_ws();
            if (peek() != ':') {
                fail("expected ':' after object key");
            }
            ++pos;
            skip_ws();
            Value item = parse_value();
            v.obj_value.emplace_back(std::move(key), std::move(item));
            skip_ws();
            const char c = peek();
            if (c == ',') {
                ++pos;
                continue;
            }
            if (c == '}') {
                ++pos;
                return v;
            }
            fail("expected ',' or '}' in object");
        }
    }

    Value parse_array() {
        ++pos;
        Value v;
        v.kind = Value::Kind::Array;
        skip_ws();
        if (peek() == ']') {
            ++pos;
            return v;
        }
        while (true) {
            skip_ws();
            v.arr_value.push_back(parse_value());
            skip_ws();
            const char c = peek();
            if (c == ',') {
                ++pos;
                continue;
            }
            if (c == ']') {
                ++pos;
                return v;
            }
            fail("expected ',' or ']' in array");
        }
    }
};

inline Value parse(const std::string& text) {
    Parser parser(text);
    return parser.parse();
}

}
