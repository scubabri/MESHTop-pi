// A small JSON reader and writer. Enough for CoreScope payloads, the settings file, and the browser API.
#pragma once
#include <map>
#include <string>
#include <vector>

struct Json {
  enum Type { NUL, BOOL, NUM, STR, ARR, OBJ } type = NUL;
  bool b = false;
  double n = 0;
  bool isInt = false;
  long long i = 0;
  std::string s;
  std::vector<Json> a;
  std::map<std::string, Json> o;

  static Json nul();
  static Json boolean(bool v);
  static Json num(double v);
  static Json integer(long long v);
  static Json str(std::string v);
  static Json arr();
  static Json obj();

  bool isNull() const { return type == NUL; }
  bool isBool() const { return type == BOOL; }
  bool isNum() const { return type == NUM; }
  bool isStr() const { return type == STR; }
  bool isArr() const { return type == ARR; }
  bool isObj() const { return type == OBJ; }

  const Json *find(const std::string &k) const;
  Json &operator[](const std::string &k);
  void push(Json v);

  std::string strv(const char *k, const std::string &def = "") const;
  double numv(const char *k, double def) const;
  int intv(const char *k, int def) const;
  bool boolv(const char *k, bool def) const;

  std::string dump() const;
  static bool parse(const char *p, size_t n, Json &out, std::string *err = nullptr);
  static bool parse(const std::string &in, Json &out, std::string *err = nullptr);
};
