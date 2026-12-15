// A small JSON reader for GitHub's answers (update.cpp): objects, arrays, strings, numbers, true/false/null.
#pragma once
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace json {

struct Value {
    enum Kind { NUL, BOOL, NUM, STR, ARR, OBJ } kind = NUL;
    bool b = false;
    double num = 0;
    std::string str;  // characters outside ASCII written as \uXXXX become '?': nothing we read has them
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;

    const Value& operator[](const char* key) const {
        static const Value none;
        for (auto& kv : obj)
            if (kv.first == key) return kv.second;
        return none;
    }
};

class Reader {
    const std::string& s_;
    size_t i_ = 0;

    void Space() {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\n' || s_[i_] == '\r' || s_[i_] == '\t')) i_++;
    }
    bool Word(const char* w) {
        const size_t n = std::string(w).size();
        if (s_.compare(i_, n, w) != 0) return false;
        i_ += n;
        return true;
    }
    bool String(std::string& out) {
        if (i_ >= s_.size() || s_[i_] != '"') return false;
        for (i_++; i_ < s_.size(); i_++) {
            char c = s_[i_];
            if (c == '"') { i_++; return true; }
            if (c == '\\') {
                if (++i_ >= s_.size()) return false;
                c = s_[i_];
                if (c == 'u') {
                    if (i_ + 4 >= s_.size()) return false;
                    const long v = strtol(s_.substr(i_ + 1, 4).c_str(), nullptr, 16);
                    c = v > 0 && v < 128 ? (char)v : '?';
                    i_ += 4;
                } else {
                    c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' || c == 'f' ? ' ' : c;
                }
            }
            out += c;
        }
        return false;
    }
    bool Read(Value& v, int depth) {
        Space();
        if (i_ >= s_.size() || depth > 32) return false;
        const char c = s_[i_];
        if (c == '"') { v.kind = Value::STR; return String(v.str); }
        if (c == '{' || c == '[') {
            const char close = c == '{' ? '}' : ']';
            v.kind = c == '{' ? Value::OBJ : Value::ARR;
            i_++;
            Space();
            if (i_ < s_.size() && s_[i_] == close) { i_++; return true; }
            for (;;) {
                std::string key;
                Value x;
                Space();
                if (c == '{') {
                    if (!String(key)) return false;
                    Space();
                    if (i_ >= s_.size() || s_[i_++] != ':') return false;
                }
                if (!Read(x, depth + 1)) return false;
                if (c == '{') v.obj.emplace_back(std::move(key), std::move(x));
                else v.arr.push_back(std::move(x));
                Space();
                if (i_ >= s_.size()) return false;
                if (s_[i_] == close) { i_++; return true; }
                if (s_[i_++] != ',') return false;
            }
        }
        if (Word("true")) { v.kind = Value::BOOL; v.b = true; return true; }
        if (Word("false")) { v.kind = Value::BOOL; return true; }
        if (Word("null")) return true;
        size_t e = i_;
        while (e < s_.size() && (isdigit((unsigned char)s_[e]) || s_[e] == '-' || s_[e] == '+' || s_[e] == '.' || s_[e] == 'e' || s_[e] == 'E')) e++;
        if (e == i_) return false;
        v.kind = Value::NUM;
        v.num = strtod(s_.substr(i_, e - i_).c_str(), nullptr);
        i_ = e;
        return true;
    }

public:
    explicit Reader(const std::string& s) : s_(s) {}
    bool Parse(Value& v) {
        if (!Read(v, 0)) return false;
        Space();
        return i_ == s_.size();
    }
};

inline bool Parse(const std::string& s, Value& v) { return Reader(s).Parse(v); }

}  // namespace json
