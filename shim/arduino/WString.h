// bobo-sifli shim (SF-M6): Arduino's String for the BoBo sources that still use it (FsHelpers.h, SystemFont,
// BoBoCloud, ...; port step 7 removes String from the shared code). Same observable
// behaviour as arduino-esp32's WString for the members BoBo calls; storage = std::string (heap, small-string
// optimised). Not a general Arduino layer.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

class __FlashStringHelper;
#ifndef F
#define F(s) (reinterpret_cast<const __FlashStringHelper*>(s))
#endif
#ifndef PSTR
#define PSTR(s) (s)
#endif

class String {
 public:
  String() = default;
  String(const char* s) : s_(s ? s : "") {}
  String(const char* s, size_t n) : s_(s ? s : "", s ? n : 0) {}
  String(const __FlashStringHelper* s) : s_(reinterpret_cast<const char*>(s)) {}
  explicit String(const std::string& s) : s_(s) {}  // not in Arduino's String: explicit, so overload sets
  explicit String(std::string&& s) : s_(std::move(s)) {}  // taking std::string_view stay unambiguous
  explicit String(std::string_view s) : s_(s) {}
  explicit String(char c) : s_(1, c) {}
  explicit String(unsigned char v, unsigned char base = 10) { fromULong(v, base); }
  explicit String(int v, unsigned char base = 10) { fromLong(v, base); }
  explicit String(unsigned int v, unsigned char base = 10) { fromULong(v, base); }
  explicit String(long v, unsigned char base = 10) { fromLong(v, base); }
  explicit String(unsigned long v, unsigned char base = 10) { fromULong(v, base); }
  explicit String(long long v, unsigned char base = 10) { fromLong(v, base); }
  explicit String(unsigned long long v, unsigned char base = 10) { fromULong(v, base); }
  explicit String(float v, unsigned int decimals = 2) { fromDouble(v, decimals); }
  explicit String(double v, unsigned int decimals = 2) { fromDouble(v, decimals); }

  const char* c_str() const { return s_.c_str(); }
  unsigned int length() const { return static_cast<unsigned int>(s_.size()); }
  bool isEmpty() const { return s_.empty(); }
  bool reserve(unsigned int n) {
    s_.reserve(n);
    return true;
  }
  void clear() { s_.clear(); }
  const std::string& str() const { return s_; }
  explicit operator bool() const { return true; }
  operator std::string_view() const { return s_; }

  char charAt(unsigned int i) const { return i < s_.size() ? s_[i] : 0; }
  void setCharAt(unsigned int i, char c) {
    if (i < s_.size()) s_[i] = c;
  }
  char operator[](unsigned int i) const { return charAt(i); }
  char& operator[](unsigned int i) { return s_[i]; }
  const char* begin() const { return s_.c_str(); }
  const char* end() const { return s_.c_str() + s_.size(); }

  String& operator=(const char* s) {
    s_ = s ? s : "";
    return *this;
  }
  String& operator=(const std::string& s) {
    s_ = s;
    return *this;
  }
  bool concat(const String& o) {
    s_ += o.s_;
    return true;
  }
  bool concat(const char* s) {
    if (s) s_ += s;
    return true;
  }
  bool concat(const char* s, unsigned int n) {
    if (s) s_.append(s, n);
    return true;
  }
  bool concat(char c) {
    s_ += c;
    return true;
  }
  bool concat(int v) { return concat(String(v)); }
  bool concat(unsigned int v) { return concat(String(v)); }
  bool concat(long v) { return concat(String(v)); }
  bool concat(unsigned long v) { return concat(String(v)); }
  bool concat(long long v) { return concat(String(v)); }
  bool concat(unsigned long long v) { return concat(String(v)); }
  bool concat(float v) { return concat(String(v)); }
  bool concat(double v) { return concat(String(v)); }
  template <class T>
  String& operator+=(const T& v) {
    concat(v);
    return *this;
  }

  int compareTo(const String& o) const { return s_.compare(o.s_); }
  bool equals(const String& o) const { return s_ == o.s_; }
  bool equals(const char* o) const { return s_ == (o ? o : ""); }
  // arduino-esp32: compares every byte of equal-length strings (no early exit), for credentials (SF-GAPS: arduino-esp32's
  // WebServer authentication, compiled unchanged).
  bool equalsConstantTime(const String& o) const {
    if (s_.size() != o.s_.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < s_.size(); ++i) diff |= static_cast<unsigned char>(s_[i] ^ o.s_[i]);
    return diff == 0;
  }
  bool equalsIgnoreCase(const String& o) const {
    if (s_.size() != o.s_.size()) return false;
    for (size_t i = 0; i < s_.size(); ++i)
      if (std::tolower(static_cast<unsigned char>(s_[i])) != std::tolower(static_cast<unsigned char>(o.s_[i])))
        return false;
    return true;
  }
  bool startsWith(const String& p) const { return s_.compare(0, p.s_.size(), p.s_) == 0; }
  bool startsWith(const String& p, unsigned int off) const {
    return off <= s_.size() && s_.compare(off, p.s_.size(), p.s_) == 0;
  }
  bool endsWith(const String& p) const {
    return s_.size() >= p.s_.size() && s_.compare(s_.size() - p.s_.size(), p.s_.size(), p.s_) == 0;
  }

  int indexOf(char c, unsigned int from = 0) const { return pos(s_.find(c, from)); }
  int indexOf(const String& p, unsigned int from = 0) const { return pos(s_.find(p.s_, from)); }
  int indexOf(const char* p, unsigned int from = 0) const { return pos(s_.find(p ? p : "", from)); }
  int lastIndexOf(char c) const { return pos(s_.rfind(c)); }
  int lastIndexOf(char c, unsigned int from) const { return pos(s_.rfind(c, from)); }
  int lastIndexOf(const String& p) const { return pos(s_.rfind(p.s_)); }
  int lastIndexOf(const String& p, unsigned int from) const { return pos(s_.rfind(p.s_, from)); }
  String substring(unsigned int from) const { return from >= s_.size() ? String() : String(s_.substr(from)); }
  String substring(unsigned int from, unsigned int to) const {
    if (from > to) std::swap(from, to);
    if (from >= s_.size()) return String();
    if (to > s_.size()) to = static_cast<unsigned int>(s_.size());
    return String(s_.substr(from, to - from));
  }

  void replace(char a, char b) {
    for (char& c : s_)
      if (c == a) c = b;
  }
  void replace(const String& a, const String& b) {
    if (a.s_.empty()) return;
    size_t p = 0;
    while ((p = s_.find(a.s_, p)) != std::string::npos) {
      s_.replace(p, a.s_.size(), b.s_);
      p += b.s_.size();
    }
  }
  void remove(unsigned int index) {
    if (index < s_.size()) s_.erase(index);
  }
  void remove(unsigned int index, unsigned int count) {
    if (index < s_.size()) s_.erase(index, count);
  }
  void toLowerCase() {
    for (char& c : s_) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  void toUpperCase() {
    for (char& c : s_) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  void trim() {
    size_t a = 0, b = s_.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s_[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s_[b - 1]))) --b;
    s_ = s_.substr(a, b - a);
  }
  long toInt() const { return std::strtol(s_.c_str(), nullptr, 10); }
  float toFloat() const { return std::strtof(s_.c_str(), nullptr); }
  double toDouble() const { return std::strtod(s_.c_str(), nullptr); }
  void toCharArray(char* buf, unsigned int size, unsigned int index = 0) const { getBytes(buf, size, index); }
  void getBytes(char* buf, unsigned int size, unsigned int index = 0) const {
    if (!buf || !size) return;
    if (index >= s_.size()) {
      buf[0] = 0;
      return;
    }
    const size_t n = std::min<size_t>(size - 1, s_.size() - index);
    memcpy(buf, s_.data() + index, n);
    buf[n] = 0;
  }

  friend bool operator==(const String& a, const String& b) { return a.s_ == b.s_; }
  friend bool operator==(const String& a, const char* b) { return a.s_ == (b ? b : ""); }
  friend bool operator==(const char* a, const String& b) { return b == a; }
  friend bool operator!=(const String& a, const String& b) { return !(a == b); }
  friend bool operator!=(const String& a, const char* b) { return !(a == b); }
  friend bool operator!=(const char* a, const String& b) { return !(b == a); }
  friend bool operator==(const std::string& a, const String& b) { return a == b.s_; }
  friend bool operator==(const String& a, const std::string& b) { return a.s_ == b; }
  friend bool operator!=(const std::string& a, const String& b) { return a != b.s_; }
  friend bool operator!=(const String& a, const std::string& b) { return a.s_ != b; }
  friend bool operator<(const String& a, const String& b) { return a.s_ < b.s_; }
  friend bool operator>(const String& a, const String& b) { return a.s_ > b.s_; }
  friend String operator+(const String& a, const String& b) { return String(a.s_ + b.s_); }
  friend String operator+(const String& a, const char* b) { return String(a.s_ + (b ? b : "")); }
  friend String operator+(const char* a, const String& b) { return String((a ? a : "") + b.s_); }
  friend String operator+(const String& a, char c) { return String(a.s_ + c); }
  template <class T, class = decltype(String(std::declval<T>()))>
  friend String operator+(const String& a, T v) {
    String r(a);
    r.concat(String(v));
    return r;
  }

 private:
  static int pos(size_t p) { return p == std::string::npos ? -1 : static_cast<int>(p); }
  void fromULong(unsigned long long v, unsigned char base) {
    char buf[72];
    char* p = buf + sizeof(buf);
    *--p = 0;
    if (base < 2 || base > 36) base = 10;
    do {
      const unsigned d = static_cast<unsigned>(v % base);
      *--p = static_cast<char>(d < 10 ? '0' + d : 'a' + d - 10);
      v /= base;
    } while (v);
    s_ = p;
  }
  void fromLong(long long v, unsigned char base) {
    if (v < 0 && base == 10) {
      fromULong(static_cast<unsigned long long>(-(v + 1)) + 1, base);
      s_.insert(s_.begin(), '-');
    } else {
      fromULong(static_cast<unsigned long long>(v), base);
    }
  }
  void fromDouble(double v, unsigned int decimals) {
    char buf[48];
    snprintf(buf, sizeof(buf), "%.*f", static_cast<int>(decimals), v);
    s_ = buf;
  }
  std::string s_;
};
