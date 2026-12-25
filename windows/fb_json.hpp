// Minimal zero-dependency JSON DOM parser for the Manager's Discover sources.
// (C++20, -fno-exceptions safe: malformed input simply yields parse() == false.)
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <utility>
#include <vector>

namespace fbjson {

struct Value {
    enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<Value> items;                          // Array
    std::vector<std::pair<std::string, Value>> members; // Object

    bool is_null() const { return type == Type::Null; }
    bool is_bool() const { return type == Type::Bool; }
    bool is_number() const { return type == Type::Number; }
    bool is_string() const { return type == Type::String; }
    bool is_array() const { return type == Type::Array; }
    bool is_object() const { return type == Type::Object; }

    const Value *get(const char *key) const {
        if (type != Type::Object || !key) return nullptr;
        for (const auto &m : members) {
            if (m.first == key) return &m.second;
        }
        return nullptr;
    }
    const Value *at(size_t i) const {
        if (type != Type::Array || i >= items.size()) return nullptr;
        return &items[i];
    }
    size_t size() const {
        if (type == Type::Array) return items.size();
        if (type == Type::Object) return members.size();
        return 0;
    }
    std::string as_str(const char *def = "") const {
        if (type == Type::String) return str;
        if (type == Type::Number) {
            char buf[64];
            snprintf(buf, sizeof(buf), "%.0f", num);
            return std::string(buf);
        }
        return def ? std::string(def) : std::string();
    }
    const char *cstr(const char *def = "") const {
        return type == Type::String ? str.c_str() : def;
    }
    int64_t as_i64(int64_t def = 0) const {
        if (type == Type::Number) return (int64_t)num;
        if (type == Type::String && !str.empty()) {
            char *end = nullptr;
            long long v = strtoll(str.c_str(), &end, 10);
            if (end && end != str.c_str()) return (int64_t)v;
        }
        return def;
    }
    double as_num(double def = 0.0) const {
        if (type == Type::Number) return num;
        if (type == Type::String && !str.empty()) {
            char *end = nullptr;
            double v = strtod(str.c_str(), &end);
            if (end && end != str.c_str()) return v;
        }
        return def;
    }
    bool as_bool(bool def = false) const {
        if (type == Type::Bool) return b;
        if (type == Type::Number) return num != 0.0;
        return def;
    }
};

namespace detail {

inline void append_utf8(std::string &out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back((char)cp);
    } else if (cp <= 0x7FFu) {
        out.push_back((char)(0xC0u | (cp >> 6)));
        out.push_back((char)(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back((char)(0xE0u | (cp >> 12)));
        out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back((char)(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back((char)(0xF0u | (cp >> 18)));
        out.push_back((char)(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back((char)(0x80u | (cp & 0x3Fu)));
    }
}

class Parser {
public:
    Parser(const char *t, size_t n) : p_(t), end_(t + n) {}

    bool run(Value &out) {
        skip_ws();
        if (p_ >= end_) return false;
        // Tolerate a UTF-8 BOM.
        if ((size_t)(end_ - p_) >= 3 && (unsigned char)p_[0] == 0xEF &&
            (unsigned char)p_[1] == 0xBB && (unsigned char)p_[2] == 0xBF) {
            p_ += 3;
            skip_ws();
        }
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return true;
    }

private:
    const char *p_;
    const char *end_;

    void skip_ws() {
        while (p_ < end_) {
            char c = *p_;
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { ++p_; continue; }
            break;
        }
    }
    bool eof() const { return p_ >= end_; }
    char peek() const { return p_ < end_ ? *p_ : '\0'; }

    bool consume_literal(const char *lit) {
        size_t n = strlen(lit);
        if ((size_t)(end_ - p_) < n) return false;
        if (memcmp(p_, lit, n) != 0) return false;
        p_ += n;
        return true;
    }

    bool parse_value(Value &out, int depth) {
        if (depth > 96) return false;
        skip_ws();
        if (eof()) return false;
        char c = peek();
        if (c == '{') return parse_object(out, depth);
        if (c == '[') return parse_array(out, depth);
        if (c == '"') {
            out.type = Value::Type::String;
            return parse_string(out.str);
        }
        if (c == 't') { if (!consume_literal("true")) return false; out.type = Value::Type::Bool; out.b = true; return true; }
        if (c == 'f') { if (!consume_literal("false")) return false; out.type = Value::Type::Bool; out.b = false; return true; }
        if (c == 'n') { if (!consume_literal("null")) return false; out.type = Value::Type::Null; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        return false;
    }

    bool parse_number(Value &out) {
        const char *start = p_;
        if (p_ < end_ && *p_ == '-') ++p_;
        bool digits = false;
        while (p_ < end_ && *p_ >= '0' && *p_ <= '9') { ++p_; digits = true; }
        if (!digits) return false;
        if (p_ < end_ && *p_ == '.') {
            ++p_;
            bool frac = false;
            while (p_ < end_ && *p_ >= '0' && *p_ <= '9') { ++p_; frac = true; }
            if (!frac) return false;
        }
        if (p_ < end_ && (*p_ == 'e' || *p_ == 'E')) {
            ++p_;
            if (p_ < end_ && (*p_ == '+' || *p_ == '-')) ++p_;
            bool exp = false;
            while (p_ < end_ && *p_ >= '0' && *p_ <= '9') { ++p_; exp = true; }
            if (!exp) return false;
        }
        std::string tmp(start, (size_t)(p_ - start));
        out.type = Value::Type::Number;
        out.num = strtod(tmp.c_str(), nullptr);
        return true;
    }

    bool parse_hex4(uint32_t &out) {
        if ((size_t)(end_ - p_) < 4) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = p_[i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        p_ += 4;
        out = v;
        return true;
    }

    bool parse_string(std::string &out) {
        if (eof() || *p_ != '"') return false;
        ++p_;
        out.clear();
        while (p_ < end_) {
            unsigned char c = (unsigned char)*p_++;
            if (c == '"') return true;
            if (c == '\\') {
                if (eof()) return false;
                char e = *p_++;
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parse_hex4(cp)) return false;
                        if (cp >= 0xD800u && cp <= 0xDBFFu && (size_t)(end_ - p_) >= 6 &&
                            p_[0] == '\\' && p_[1] == 'u') {
                            p_ += 2;
                            uint32_t lo = 0;
                            if (!parse_hex4(lo)) return false;
                            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                                cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                            } else {
                                append_utf8(out, cp);
                                cp = lo;
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default: return false;
                }
            } else {
                out.push_back((char)c);
            }
        }
        return false;
    }

    bool parse_array(Value &out, int depth) {
        out.type = Value::Type::Array;
        ++p_; // '['
        skip_ws();
        if (!eof() && peek() == ']') { ++p_; return true; }
        for (;;) {
            Value v;
            if (!parse_value(v, depth + 1)) return false;
            out.items.push_back(std::move(v));
            skip_ws();
            if (eof()) return false;
            char c = *p_++;
            if (c == ']') return true;
            if (c != ',') return false;
        }
    }

    bool parse_object(Value &out, int depth) {
        out.type = Value::Type::Object;
        ++p_; // '{'
        skip_ws();
        if (!eof() && peek() == '}') { ++p_; return true; }
        for (;;) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (eof() || *p_ != ':') return false;
            ++p_;
            Value v;
            if (!parse_value(v, depth + 1)) return false;
            out.members.emplace_back(std::move(key), std::move(v));
            skip_ws();
            if (eof()) return false;
            char c = *p_++;
            if (c == '}') return true;
            if (c != ',') return false;
        }
    }
};

} // namespace detail

inline bool parse(const char *text, size_t len, Value &out) {
    if (!text) return false;
    out = Value();
    detail::Parser p(text, len);
    return p.run(out);
}

} // namespace fbjson
