// Small JSON value + parser for the patch tree the Zorp page sends (no JUCE, so the DSP stays testable offline).
#pragma once
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace zorp {

struct JVal {
    enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
    double n = 0; bool b = false; std::string s;
    std::vector<JVal> a; std::map<std::string, JVal> o;

    static const JVal& none() { static const JVal z; return z; }
    bool isNull() const { return t == Null; }
    bool isNum() const { return t == Num; }
    bool isArr() const { return t == Arr; }
    bool isObj() const { return t == Obj; }
    bool isStr() const { return t == Str; }
    const JVal& operator[](const char* k) const { if (t != Obj) return none(); auto it = o.find(k); return it == o.end() ? none() : it->second; }
    const JVal& operator[](const std::string& k) const { return (*this)[k.c_str()]; }
    const JVal& operator[](size_t i) const { return (t == Arr && i < a.size()) ? a[i] : none(); }
    size_t size() const { return t == Arr ? a.size() : t == Obj ? o.size() : 0; }
    bool has(const char* k) const { return t == Obj && o.count(k); }
    double num(double d = 0) const { return t == Num && std::isfinite(n) ? n : t == Bool ? (b ? 1 : 0) : d; }
    float f(float d = 0) const { return float(num(d)); }
    int i(int d = 0) const { return t == Num ? int(std::lround(n)) : t == Bool ? (b ? 1 : 0) : d; }
    bool truthy(bool d = false) const { return t == Bool ? b : t == Num ? n != 0 : t == Str ? !s.empty() : t == Null ? d : true; }
    std::string str(const std::string& d = "") const { return t == Str ? s : d; }
    // path lookup "osc1.ph.offset"
    const JVal& at(const std::string& path) const {
        const JVal* v = this; size_t p = 0;
        while (p <= path.size()) { size_t q = path.find('.', p); if (q == std::string::npos) q = path.size(); const std::string k = path.substr(p, q - p); v = v->isArr() && !k.empty() && std::isdigit((unsigned char)k[0]) ? &(*v)[size_t(std::stoul(k))] : &(*v)[k]; if (v->isNull()) return none(); p = q + 1; }
        return *v;
    }

    // ---- parse ----
    static JVal parse(const std::string& src, bool* ok = nullptr) {
        size_t i = 0; JVal v; bool good = parseVal(src, i, v, 0); skip(src, i);
        if (ok) *ok = good && i == src.size();
        return good ? v : JVal();
    }
    std::string dump() const {
        std::string out; dumpTo(out); return out;
    }

private:
    static void skip(const std::string& s, size_t& i) { while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) i++; }
    static bool parseStr(const std::string& s, size_t& i, std::string& out) {
        if (s[i] != '"') return false; i++;
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c != '\\') { out += c; continue; }
            if (i >= s.size()) return false;
            char e = s[i++];
            switch (e) {
                case 'n': out += '\n'; break; case 't': out += '\t'; break; case 'r': out += '\r'; break;
                case 'b': out += '\b'; break; case 'f': out += '\f'; break;
                case 'u': {
                    if (i + 4 > s.size()) return false; unsigned cp = unsigned(std::strtoul(s.substr(i, 4).c_str(), nullptr, 16)); i += 4;
                    if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') { unsigned lo = unsigned(std::strtoul(s.substr(i + 2, 4).c_str(), nullptr, 16)); i += 6; cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); }
                    if (cp < 0x80) out += char(cp);
                    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 63)); }
                    else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
                    else { out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 63)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
                    break;
                }
                default: out += e;
            }
        }
        if (i >= s.size()) return false; i++; return true;
    }
    static bool parseVal(const std::string& s, size_t& i, JVal& v, int depth) {
        if (depth > 64) return false;
        skip(s, i); if (i >= s.size()) return false;
        char c = s[i];
        if (c == '{') {
            v.t = Obj; i++; skip(s, i); if (i < s.size() && s[i] == '}') { i++; return true; }
            while (i < s.size()) {
                skip(s, i); std::string k; if (!parseStr(s, i, k)) return false; skip(s, i);
                if (i >= s.size() || s[i] != ':') return false; i++;
                JVal x; if (!parseVal(s, i, x, depth + 1)) return false; v.o[k] = std::move(x);
                skip(s, i); if (i < s.size() && s[i] == ',') { i++; continue; } if (i < s.size() && s[i] == '}') { i++; return true; } return false;
            }
            return false;
        }
        if (c == '[') {
            v.t = Arr; i++; skip(s, i); if (i < s.size() && s[i] == ']') { i++; return true; }
            while (i < s.size()) {
                JVal x; if (!parseVal(s, i, x, depth + 1)) return false; v.a.push_back(std::move(x));
                skip(s, i); if (i < s.size() && s[i] == ',') { i++; continue; } if (i < s.size() && s[i] == ']') { i++; return true; } return false;
            }
            return false;
        }
        if (c == '"') { v.t = Str; return parseStr(s, i, v.s); }
        if (s.compare(i, 4, "true") == 0) { v.t = Bool; v.b = true; i += 4; return true; }
        if (s.compare(i, 5, "false") == 0) { v.t = Bool; v.b = false; i += 5; return true; }
        if (s.compare(i, 4, "null") == 0) { v.t = Null; i += 4; return true; }
        const char* st = s.c_str() + i; char* end = nullptr; double d = std::strtod(st, &end);
        if (end == st) return false; v.t = Num; v.n = d; i += size_t(end - st); return true;
    }
    static void dumpStr(std::string& out, const std::string& x) {
        out += '"';
        for (unsigned char c : x) {
            if (c == '"') out += "\\\""; else if (c == '\\') out += "\\\\"; else if (c == '\n') out += "\\n"; else if (c == '\r') out += "\\r"; else if (c == '\t') out += "\\t";
            else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; } else out += char(c);
        }
        out += '"';
    }
    void dumpTo(std::string& out) const {
        switch (t) {
            case Null: out += "null"; break;
            case Bool: out += b ? "true" : "false"; break;
            case Num: { if (!std::isfinite(n)) { out += "null"; break; } char b2[32]; std::snprintf(b2, sizeof b2, "%.17g", n); out += b2; break; }
            case Str: dumpStr(out, s); break;
            case Arr: { out += '['; bool first = true; for (auto& x : a) { if (!first) out += ','; first = false; x.dumpTo(out); } out += ']'; break; }
            case Obj: { out += '{'; bool first = true; for (auto& kv : o) { if (!first) out += ','; first = false; dumpStr(out, kv.first); out += ':'; kv.second.dumpTo(out); } out += '}'; break; }
        }
    }
};

} // namespace zorp
