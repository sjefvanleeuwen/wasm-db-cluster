#pragma once

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace typed_values {
using J = nlohmann::json;
inline constexpr char tag[] = "$raftdb.scalar/v1";
inline constexpr std::size_t max_digits = 128;
inline constexpr std::size_t max_scale = 64;
inline constexpr std::size_t max_fractional_seconds = 9;
inline constexpr std::size_t max_bytes = 4096;

enum class Kind { none, bigint, decimal, bytes, date, time, instant, zone };

struct Scalar {
 Kind kind = Kind::none;
 std::string_view text{};
 explicit operator bool() const { return kind != Kind::none; }
};

inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
inline bool digits(std::string_view value) {
 if (value.empty()) return false;
 for (char c : value) if (!digit(c)) return false;
 return true;
}

inline int number(std::string_view digits) {
 int value = 0;
 for (char c : digits) value = value * 10 + c - '0';
 return value;
}

inline bool leap_year(int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }
inline bool date_valid(std::string_view value) {
 if (value.size() != 10 || value[4] != '-' || value[7] != '-' ||
     !digits(value.substr(0,4)) || !digits(value.substr(5,2)) || !digits(value.substr(8,2))) return false;
 const int year = number(value.substr(0,4)), month = number(value.substr(5,2)), day = number(value.substr(8,2));
 if (!year || month < 1 || month > 12) return false;
 constexpr int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
 return day >= 1 && day <= days[month-1] + (month == 2 && leap_year(year));
}

inline bool time_valid(std::string_view value) {
 if (value.size() < 8 || value.size() > 9 + max_fractional_seconds || value[2] != ':' || value[5] != ':' ||
     !digits(value.substr(0,2)) || !digits(value.substr(3,2)) || !digits(value.substr(6,2))) return false;
 if (number(value.substr(0,2)) > 23 || number(value.substr(3,2)) > 59 || number(value.substr(6,2)) > 59) return false;
 return value.size() == 8 || (value[8] == '.' && digits(value.substr(9)));
}

inline bool instant_valid(std::string_view value) {
 return value.size() >= 20 && value[10] == 'T' && value.back() == 'Z' &&
        date_valid(value.substr(0,10)) && time_valid(value.substr(11,value.size()-12));
}

inline bool zone_valid(std::string_view value) {
 if (value.empty() || value.size() > 128) return false;
 bool component_start = true;
 for (char c : value) {
  if (component_start && !alpha(c) && !digit(c)) return false;
  if (c != '/' && c != '_' && c != '-' && c != '+' && !alpha(c) && !digit(c)) return false;
  component_start = c == '/';
 }
 return !component_start;
}

inline int base64_digit(char c) {
 if (c >= 'A' && c <= 'Z') return c-'A';
 if (c >= 'a' && c <= 'z') return c-'a'+26;
 if (digit(c)) return c-'0'+52;
 if (c == '+') return 62;
 if (c == '/') return 63;
 return -1;
}

inline bool bytes_valid(std::string_view value) {
 if (value.empty()) return true;
 if (value.size() % 4 || value.size() > 4*((max_bytes+2)/3)) return false;
 const std::size_t padding = value.back() != '=' ? 0 : value[value.size()-2] == '=' ? 2 : 1;
 if (value.size()/4*3-padding > max_bytes) return false;
 for (std::size_t i = 0; i < value.size()-padding; ++i) if (base64_digit(value[i]) < 0) return false;
 if (!padding) return true;
 const int last = base64_digit(value[value.size()-padding-1]);
 return (last & (padding == 1 ? 3 : 15)) == 0;
}

inline std::string_view trim_fraction(std::string_view value) {
 while (!value.empty() && value.back() == '0') value.remove_suffix(1);
 return value;
}

struct DecimalParts {
 bool negative;
 std::string_view whole;
 std::string_view fraction;
};

inline DecimalParts parts(std::string_view value) {
 const bool negative = !value.empty() && value.front() == '-';
 if (negative) value.remove_prefix(1);
 const auto point = value.find('.');
 return {negative, value.substr(0,point), point == value.npos ? std::string_view{} : value.substr(point+1)};
}

inline bool decimal_valid(std::string_view value, bool fraction_allowed) {
 const auto n = parts(value);
 if (!digits(n.whole) || (n.whole.size() > 1 && n.whole.front() == '0')) return false;
 if (value.find('.') != value.npos && (!fraction_allowed || !digits(n.fraction))) return false;
 if (n.whole.size() + n.fraction.size() > max_digits || n.fraction.size() > max_scale) return false;
 return fraction_allowed || !n.negative || n.whole != "0";
}

inline const char* kind_name(Kind kind) {
 switch (kind) {
 case Kind::bigint: return "bigint";
 case Kind::decimal: return "decimal";
 case Kind::bytes: return "bytes";
 case Kind::date: return "date";
 case Kind::time: return "time";
 case Kind::instant: return "instant";
 case Kind::zone: return "zone";
 default: return "";
 }
}

inline Scalar scalar(const J& value) {
 if (!value.is_object() || value.size() != 1) return {};
 const auto tagged = value.find(tag);
 if (tagged == value.end() || !tagged->is_object() || tagged->size() != 2) return {};
 const auto type = tagged->find("type"), data = tagged->find("value");
 if (type == tagged->end() || data == tagged->end() || !type->is_string() || !data->is_string()) return {};
 const auto& kind = type->get_ref<const std::string&>();
 const auto& text = data->get_ref<const std::string&>();
 if (kind == "bigint" && decimal_valid(text,false)) return {Kind::bigint,text};
 if (kind == "decimal" && decimal_valid(text,true)) return {Kind::decimal,text};
 if (kind == "bytes" && bytes_valid(text)) return {Kind::bytes,text};
 if (kind == "date" && date_valid(text)) return {Kind::date,text};
 if (kind == "time" && time_valid(text)) return {Kind::time,text};
 if (kind == "instant" && instant_valid(text)) return {Kind::instant,text};
 if (kind == "zone" && zone_valid(text)) return {Kind::zone,text};
 return {};
}

inline J encode(Kind kind, std::string text) {
 return {{tag, {{"type",kind_name(kind)}, {"value",std::move(text)}}}};
}

// Untyped legacy writes can store arbitrary JSON. Explicit typed writes
// reserve the tag and reject a malformed value before altering committed data.
inline void validate_tree(const J& value, int depth = 0) {
 if (depth > 32) throw std::runtime_error("Typed JSON depth exceeded");
 if (value.is_object() && value.contains(tag)) {
  if (!scalar(value)) throw std::runtime_error("Invalid typed scalar or unsupported precision");
  return;
 }
 if (value.is_object() || value.is_array()) for (const auto& entry : value) validate_tree(entry,depth+1);
}

inline std::string_view time_key(std::string_view text) {
 const auto point = text.find('.');
 if (point == text.npos) return text;
 const auto fraction = trim_fraction(text.substr(point+1));
 return text.substr(0,fraction.empty() ? point : point+1+fraction.size());
}

inline std::string decimal_key(std::string_view text) {
 const auto n = parts(text);
 const auto fraction = trim_fraction(n.fraction);
 std::string result;
 if (n.negative && (n.whole != "0" || !fraction.empty())) result += '-';
 result += n.whole;
 if (!fraction.empty()) { result += '.'; result += fraction; }
 return result;
}

inline J equality_key(Scalar value) {
 if (value.kind == Kind::decimal) return encode(value.kind,decimal_key(value.text));
 if (value.kind == Kind::time) return encode(value.kind,std::string(time_key(value.text)));
 if (value.kind == Kind::instant) {
  value.text.remove_suffix(1);
  return encode(value.kind,std::string(time_key(value.text))+'Z');
 }
 return encode(value.kind,std::string(value.text));
}

inline int ordering(std::string_view a, std::string_view b) { return a == b ? 0 : a < b ? -1 : 1; }

inline int compare(Scalar a, Scalar b) {
 if (a.kind != b.kind || !a || !b) throw std::runtime_error("Incompatible typed scalars");
 if (a.kind == Kind::bigint || a.kind == Kind::decimal) {
  const auto x = parts(a.text), y = parts(b.text);
  const auto xf = trim_fraction(x.fraction), yf = trim_fraction(y.fraction);
  const bool xn = x.negative && (x.whole != "0" || !xf.empty());
  const bool yn = y.negative && (y.whole != "0" || !yf.empty());
  if (xn != yn) return xn ? -1 : 1;
  const int magnitude = x.whole.size() != y.whole.size() ? (x.whole.size() < y.whole.size() ? -1 : 1) :
                        x.whole != y.whole ? ordering(x.whole,y.whole) : ordering(xf,yf);
  return xn ? -magnitude : magnitude;
 }
 if (a.kind == Kind::bytes) {
  // Canonical base64 sextets compare in byte order when padding sorts first.
  for (std::size_t i = 0; i < a.text.size() && i < b.text.size(); ++i) {
   const auto x = base64_digit(a.text[i]), y = base64_digit(b.text[i]);
   if (x != y) return x < y ? -1 : 1;
  }
  return a.text.size() == b.text.size() ? 0 : a.text.size() < b.text.size() ? -1 : 1;
 }
 if (a.kind == Kind::instant) { a.text.remove_suffix(1); b.text.remove_suffix(1); }
 if (a.kind == Kind::instant || a.kind == Kind::time) return ordering(time_key(a.text),time_key(b.text));
 return ordering(a.text,b.text);
}

enum class Arithmetic { add, subtract, multiply };

inline std::string_view significant_digits(std::string_view value) {
 const auto first = value.find_first_not_of('0');
 return value.substr(first == value.npos ? value.size()-1 : first);
}

inline std::string coefficient(const DecimalParts& value, std::size_t scale) {
 std::string result(value.whole);
 result += value.fraction;
 result.append(scale-value.fraction.size(),'0');
 return std::string(significant_digits(result));
}

inline std::string add_digits(std::string_view a, std::string_view b) {
 std::string result;
 int carry = 0;
 while (!a.empty() || !b.empty() || carry) {
  int total = carry;
  for (auto* operand : {&a,&b}) if (!operand->empty()) {
   total += operand->back()-'0';
   operand->remove_suffix(1);
  }
  result += char('0'+total%10);
  carry = total/10;
 }
 std::reverse(result.begin(),result.end());
 return result;
}

// The caller orders the coefficients before subtracting.
inline std::string subtract_digits(std::string a, std::string_view b) {
 int borrow = 0;
 for (auto i = a.rbegin(); i != a.rend(); ++i) {
  int difference = *i-'0'-borrow;
  if (!b.empty()) { difference -= b.back()-'0'; b.remove_suffix(1); }
  borrow = difference < 0;
  *i = char('0'+difference+10*borrow);
 }
 return std::string(significant_digits(a));
}

inline std::string multiply_digits(std::string_view a, std::string_view b) {
 std::vector<int> digits(a.size()+b.size());
 for (std::size_t i = 0; i < a.size(); ++i)
  for (std::size_t j = 0; j < b.size(); ++j)
   digits[i+j+1] += (a[i]-'0')*(b[j]-'0');
 for (std::size_t i = digits.size()-1; i > 0; --i) {
  digits[i-1] += digits[i]/10;
  digits[i] %= 10;
 }
 std::string result;
 for (int digit : digits) result += char('0'+digit);
 return std::string(significant_digits(result));
}

inline J calculate(Arithmetic op, Scalar a, Scalar b) {
 if (a.kind != b.kind || (a.kind != Kind::bigint && a.kind != Kind::decimal))
  throw std::runtime_error("Exact arithmetic requires two decimals or two bigints");
 auto x = parts(a.text), y = parts(b.text);
 const std::size_t scale = op == Arithmetic::multiply ? x.fraction.size()+y.fraction.size() :
                           std::max(x.fraction.size(),y.fraction.size());
 if (scale > max_scale) throw std::runtime_error("Exact arithmetic exceeds supported scale");
 bool negative = x.negative;
 std::string result;
 if (op == Arithmetic::multiply) {
  result = multiply_digits(coefficient(x,x.fraction.size()),coefficient(y,y.fraction.size()));
  negative = x.negative != y.negative;
 } else {
  if (op == Arithmetic::subtract) y.negative = !y.negative;
  auto ax = coefficient(x,scale), by = coefficient(y,scale);
  if (x.negative == y.negative) result = add_digits(ax,by);
  else {
   bool swap = ax.size() != by.size() ? ax.size() < by.size() : ax < by;
   negative = swap ? y.negative : x.negative;
   result = swap ? subtract_digits(std::move(by),ax) : subtract_digits(std::move(ax),by);
  }
 }
 const bool nonzero = result != "0";
 if (result.size() <= scale) result.insert(0,scale+1-result.size(),'0');
 if (result.size() > max_digits) throw std::runtime_error("Exact arithmetic exceeds supported precision");
 if (scale) result.insert(result.size()-scale,1,'.');
 if (negative && nonzero) result.insert(0,1,'-');
 return encode(a.kind,std::move(result));
}
}
