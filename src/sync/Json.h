// A small JSON reader (from WoodshedBrick, by the same author), for Syncthing's REST answers: parses the whole text into a tree of values. No exceptions:
// parse() returns false with a message on bad input (truncated files, wrong syntax, too deep).
#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace twill {

class Json {
 public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  // Parses `text`; on failure returns false and sets `error` (with the byte offset).
  static bool parse(const std::string& text, Json& out, std::string& error);

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::Null; }
  bool is_number() const { return type_ == Type::Number; }
  bool is_string() const { return type_ == Type::String; }
  bool is_array() const { return type_ == Type::Array; }
  bool is_object() const { return type_ == Type::Object; }

  // Object member by key; a shared null value if absent or this isn't an object.
  const Json& operator[](const char* key) const;
  // Array element; a shared null value if out of range or this isn't an array.
  const Json& operator[](size_t i) const;
  size_t size() const { return type_ == Type::Array ? items_.size() : type_ == Type::Object ? members_.size() : 0; }
  bool has(const char* key) const;

  // Typed reads with a fallback for missing or mistyped values.
  double number(double fallback = 0) const { return type_ == Type::Number ? num_ : fallback; }
  bool boolean(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }
  const std::string& string() const;  // "" unless a string
  std::string string_or(const char* fallback) const { return type_ == Type::String ? str_ : fallback; }

  const std::vector<std::pair<std::string, Json>>& members() const { return members_; }

 private:
  friend class JsonParser;
  Type type_ = Type::Null;
  bool bool_ = false;
  double num_ = 0;
  std::string str_;
  std::vector<Json> items_;
  std::vector<std::pair<std::string, Json>> members_;
};

}  // namespace twill
