#pragma once
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace api {
using std::string;
using std::to_string;
using std::vector;

inline void check(bool ok, const string& why) {
    if (!ok) throw std::runtime_error(why);
}

// JSON numbers keep their spelling. Integer fields never accept floats or booleans.
struct J {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    string value;
    vector<J> list;
    std::map<string, J> members;

    J() = default;
    J(const char* v) : kind(String), value(v) {}
    J(string v) : kind(String), value(std::move(v)) {}
    J(bool v) : kind(Bool), value(v ? "true" : "false") {}
    J(int v) : kind(Number), value(to_string(v)) {}
    J(uint64_t v) : kind(Number), value(to_string(v)) {}
    static J object(std::initializer_list<std::pair<const string, J>> fields = {}) {
        J j;
        j.kind = Object;
        j.members = fields;
        return j;
    }
    static J array() { J j; j.kind = Array; return j; }
    bool absent() const { return kind == Null; }
    bool has(const string& key) const { return members.find(key) != members.end(); }
    const J& at(const string& key) const {
        auto i = members.find(key);
        check(i != members.end(), "Missing field " + key);
        return i->second;
    }
    J get(const string& key, J fallback) const { return has(key) ? at(key) : fallback; }
    J& operator[](const string& key) {
        check(kind == Object, "Expected a JSON object");
        return members[key];
    }
    const string& str() const {
        check(kind == String, "Expected a string");
        return value;
    }
    bool flag() const { check(kind == Bool, "Expected a boolean"); return value == "true"; }
    uint64_t num(uint64_t lo = 0, uint64_t hi = INT64_MAX) const {
        check(kind == Number && value.find_first_not_of("0123456789") == string::npos,
              "Expected an unsigned integer");
        errno = 0;
        auto n = std::strtoull(value.c_str(), nullptr, 10);
        check(!errno && n >= lo && n <= hi, "Integer out of range");
        return n;
    }
    void fields(const string& required, const string& optional = "") const {
        check(kind == Object, "Expected a JSON object");
        string keys = " " + required + " " + optional + " ";
        for (const auto& entry : members) {
            const auto& key = entry.first;
            check(!key.empty() && key.find(' ') == string::npos &&
                  keys.find(" " + key + " ") != string::npos, "Unsupported field " + key);
        }
        for (size_t i = 0; i < required.size();) {
            auto end = required.find(' ', i);
            at(required.substr(i, end - i));
            if (end == string::npos) break;
            i = end + 1;
        }
    }
    void update(const J& other) {
        check(kind == Object && other.kind == Object, "Expected objects");
        for (const auto& entry : other.members) members[entry.first] = entry.second;
    }
    void merge(const J& patch) {
        if (patch.kind != Object) { *this = patch; return; }
        if (kind != Object) *this = object();
        for (const auto& [key, item] : patch.members) {
            if (item.absent()) members.erase(key);
            else members[key].merge(item);
        }
    }
    static void quote(string& out, const string& v) {
        const char* hex = "0123456789abcdef";
        out += '"';
        for (unsigned char c : v) {
            if (c < 32) {
                out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15];
            } else {
                if (c == '\\' || c == '"') out += '\\';
                out += char(c);
            }
        }
        out += '"';
    }
    void append(string& out, unsigned depth) const {
        check(depth <= 160, "JSON nesting limit exceeded");
        if (kind == Null) out += "null";
        else if (kind == String) quote(out, value);
        else if (kind == Object || kind == Array) {
            out += kind == Object ? '{' : '[';
            bool first = true;
            for (const auto& [key, item] : members) {
                if (!first) out += ',';
                first = false;
                quote(out, key); out += ':';
                item.append(out, depth + 1);
            }
            for (const auto& item : list) {
                if (!first) out += ',';
                first = false;
                item.append(out, depth + 1);
            }
            out += kind == Object ? '}' : ']';
        } else out += value;
    }
    string dump() const { string out; append(out, 0); return out; }
};

struct Parser {
    const string& text;
    size_t pos = 0;
    char peek() const { return pos == text.size() ? 0 : text[pos]; }
    char take() { check(pos < text.size(), "Truncated JSON"); return text[pos++]; }
    bool eat(char c) { if (peek() != c) return false; ++pos; return true; }
    void ws() { while (eat(' ') || eat('\n') || eat('\r') || eat('\t')) {} }
    unsigned hex4() {
        unsigned v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = take();
            v *= 16;
            if (c >= '0' && c <= '9') v += c - '0';
            else if (c >= 'a' && c <= 'f') v += c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v += c - 'A' + 10;
            else throw std::runtime_error("Invalid JSON escape");
        }
        return v;
    }
    static void unicode(string& out, unsigned u) {
        check(u <= 0x10ffff && !(u >= 0xd800 && u <= 0xdfff), "Invalid Unicode code point");
        if (u <= 127) { out += char(u); return; }
        int n = u < 2048 ? 1 : u < 65536 ? 2 : 3;
        out += char((n == 1 ? 0xc0 : n == 2 ? 0xe0 : 0xf0) | (u >> (6*n)));
        while (n--) out += char(0x80 | ((u >> (6*n)) & 63));
    }
    string quoted() {
        check(eat('"'), "Expected JSON string");
        string out;
        while (!eat('"')) {
            unsigned char c = take();
            check(c >= 32, "Invalid control character");
            if (c >= 128) {
                check(c >= 0xc2 && c < 0xf5, "Invalid UTF-8");
                unsigned n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
                unsigned u = c & (63 >> n);
                for (unsigned i = 0; i < n; ++i) {
                    unsigned char next = take();
                    check((next & 192) == 128, "Invalid UTF-8");
                    u = u*64 + (next & 63);
                }
                check(u >= (n == 1 ? 128u : n == 2 ? 2048u : 65536u), "Overlong UTF-8");
                unicode(out, u);
            } else if (c != '\\') out += char(c);
            else {
                char esc = take();
                if (esc == 'u') {
                    unsigned u = hex4();
                    if (u >= 0xd800 && u <= 0xdbff) {
                        check(eat('\\') && eat('u'), "Missing low surrogate");
                        auto l = hex4();
                        check(l >= 0xdc00 && l <= 0xdfff, "Invalid low surrogate");
                        u = 0x10000 + (u - 0xd800)*1024 + l - 0xdc00;
                    }
                    unicode(out, u);
                } else {
                    size_t at = string("\"\\/bfnrt").find(esc);
                    check(at != string::npos, "Invalid JSON escape");
                    out += "\"\\/\b\f\n\r\t"[at];
                }
            }
        }
        return out;
    }
    void digits() {
        auto start = pos;
        while (peek() >= '0' && peek() <= '9') ++pos;
        check(pos != start, "Invalid number");
    }
    J parse(unsigned depth) {
        check(depth <= 128, "JSON nesting limit exceeded");
        ws();
        if (peek() == '"') return quoted();
        if (peek() == '{' || peek() == '[') {
            bool obj = take() == '{';
            J j = obj ? J::object() : J::array();
            char close = obj ? '}' : ']';
            ws();
            if (eat(close)) return j;
            do {
                ws();
                if (obj) {
                    auto key = quoted(); ws();
                    check(!j.has(key) && eat(':'), "Duplicate or malformed JSON field");
                    j[key] = parse(depth + 1);
                } else j.list.push_back(parse(depth + 1));
                ws();
            } while (eat(','));
            check(eat(close), "Invalid JSON container");
            return j;
        }
        if (!text.compare(pos, 4, "true")) { pos += 4; return true; }
        if (!text.compare(pos, 5, "false")) { pos += 5; return false; }
        if (!text.compare(pos, 4, "null")) { pos += 4; return {}; }
        size_t start = pos;
        eat('-');
        if (!eat('0')) digits();
        if (eat('.')) digits();
        if (eat('E') || eat('e')) { if (!eat('+')) eat('-'); digits(); }
        J n;
        n.kind = J::Number;
        n.value = text.substr(start, pos - start);
        check(std::isfinite(std::strtod(n.value.c_str(), nullptr)), "Number out of range");
        return n;
    }
    J object() {
        J j = parse(0);
        ws();
        check(pos == text.size() && j.kind == J::Object, "Expected one JSON object");
        return j;
    }
};
} // namespace api
