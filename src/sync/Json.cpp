#include "sync/Json.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace twill {

namespace {
const Json kNull;
const std::string kEmpty;
constexpr int kMaxDepth = 64;
}  // namespace

class JsonParser {
 public:
  explicit JsonParser(const std::string& t) : s_(t.data()), n_(t.size()) {}

  bool document(Json& out, std::string& error) {
    skip_ws();
    if (!value(out, 0)) {
      error = err_.empty() ? "invalid JSON" : err_;
      return false;
    }
    skip_ws();
    if (i_ != n_) {
      fail("unexpected text after the end");
      error = err_;
      return false;
    }
    return true;
  }

 private:
  bool fail(const char* what) {
    if (err_.empty()) {
      char buf[96];
      std::snprintf(buf, sizeof buf, "%s at byte %zu", what, i_);
      err_ = buf;
    }
    return false;
  }
  void skip_ws() {
    while (i_ < n_ && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_;
  }
  bool literal(const char* word) {
    const size_t len = std::strlen(word);
    if (n_ - i_ < len || std::memcmp(s_ + i_, word, len) != 0) return fail("unknown word");
    i_ += len;
    return true;
  }

  bool value(Json& v, int depth) {
    if (depth > kMaxDepth) return fail("nested too deeply");
    if (i_ >= n_) return fail("unexpected end of file");
    const char c = s_[i_];
    if (c == '{') return object(v, depth);
    if (c == '[') return array(v, depth);
    if (c == '"') {
      v.type_ = Json::Type::String;
      return string(v.str_);
    }
    if (c == 't') { v.type_ = Json::Type::Bool; v.bool_ = true; return literal("true"); }
    if (c == 'f') { v.type_ = Json::Type::Bool; v.bool_ = false; return literal("false"); }
    if (c == 'n') { v.type_ = Json::Type::Null; return literal("null"); }
    if (c == '-' || (c >= '0' && c <= '9')) return number(v);
    return fail("unexpected character");
  }

  bool number(Json& v) {
    const size_t start = i_;
    if (s_[i_] == '-') ++i_;
    bool digits = false;
    while (i_ < n_ && ((s_[i_] >= '0' && s_[i_] <= '9') || s_[i_] == '.' || s_[i_] == 'e' ||
                       s_[i_] == 'E' || s_[i_] == '+' || s_[i_] == '-')) {
      if (s_[i_] >= '0' && s_[i_] <= '9') digits = true;
      ++i_;
    }
    if (!digits) return fail("bad number");
    const std::string text(s_ + start, i_ - start);
    char* end = nullptr;
    v.type_ = Json::Type::Number;
    v.num_ = std::strtod(text.c_str(), &end);
    if (!end || *end != '\0') return fail("bad number");
    return true;
  }

  static void put_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out += char(cp);
    } else if (cp < 0x800) {
      out += char(0xC0 | (cp >> 6));
      out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += char(0xE0 | (cp >> 12));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    } else {
      out += char(0xF0 | (cp >> 18));
      out += char(0x80 | ((cp >> 12) & 0x3F));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    }
  }

  bool hex4(unsigned& cp) {
    if (n_ - i_ < 4) return fail("bad \\u escape");
    cp = 0;
    for (int k = 0; k < 4; ++k) {
      const char h = s_[i_++];
      cp <<= 4;
      if (h >= '0' && h <= '9') cp |= unsigned(h - '0');
      else if (h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
      else if (h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
      else return fail("bad \\u escape");
    }
    return true;
  }

  bool string(std::string& out) {
    ++i_;  // opening quote
    out.clear();
    while (i_ < n_) {
      const char c = s_[i_++];
      if (c == '"') return true;
      if (static_cast<unsigned char>(c) < 0x20) return fail("control character in a string");
      if (c != '\\') {
        out += c;
        continue;
      }
      if (i_ >= n_) break;
      const char e = s_[i_++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          unsigned cp = 0;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp <= 0xDBFF) {  // surrogate pair
            unsigned lo = 0;
            if (n_ - i_ < 6 || s_[i_] != '\\' || s_[i_ + 1] != 'u') return fail("lone surrogate");
            i_ += 2;
            if (!hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return fail("bad surrogate pair");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          }
          put_utf8(out, cp);
          break;
        }
        default: return fail("bad escape");
      }
    }
    return fail("unterminated string");
  }

  bool array(Json& v, int depth) {
    v.type_ = Json::Type::Array;
    ++i_;
    skip_ws();
    if (i_ < n_ && s_[i_] == ']') { ++i_; return true; }
    for (;;) {
      v.items_.emplace_back();
      skip_ws();
      if (!value(v.items_.back(), depth + 1)) return false;
      skip_ws();
      if (i_ >= n_) return fail("unexpected end of file in an array");
      if (s_[i_] == ',') { ++i_; continue; }
      if (s_[i_] == ']') { ++i_; return true; }
      return fail("expected , or ]");
    }
  }

  bool object(Json& v, int depth) {
    v.type_ = Json::Type::Object;
    ++i_;
    skip_ws();
    if (i_ < n_ && s_[i_] == '}') { ++i_; return true; }
    for (;;) {
      skip_ws();
      if (i_ >= n_) return fail("unexpected end of file in an object");
      if (s_[i_] != '"') return fail("expected a key");
      std::string key;
      if (!string(key)) return false;
      skip_ws();
      if (i_ >= n_ || s_[i_] != ':') return fail("expected :");
      ++i_;
      skip_ws();
      v.members_.emplace_back(std::move(key), Json());
      if (!value(v.members_.back().second, depth + 1)) return false;
      skip_ws();
      if (i_ >= n_) return fail("unexpected end of file in an object");
      if (s_[i_] == ',') { ++i_; continue; }
      if (s_[i_] == '}') { ++i_; return true; }
      return fail("expected , or }");
    }
  }

  const char* s_;
  size_t n_;
  size_t i_ = 0;
  std::string err_;
};

bool Json::parse(const std::string& text, Json& out, std::string& error) {
  out = Json();
  JsonParser p(text);
  if (p.document(out, error)) return true;
  out = Json();
  return false;
}

const Json& Json::operator[](const char* key) const {
  if (type_ != Type::Object) return kNull;
  for (const auto& m : members_)
    if (m.first == key) return m.second;
  return kNull;
}

const Json& Json::operator[](size_t i) const {
  return type_ == Type::Array && i < items_.size() ? items_[i] : kNull;
}

bool Json::has(const char* key) const {
  if (type_ != Type::Object) return false;
  for (const auto& m : members_)
    if (m.first == key) return true;
  return false;
}

const std::string& Json::string() const { return type_ == Type::String ? str_ : kEmpty; }

}  // namespace twill
