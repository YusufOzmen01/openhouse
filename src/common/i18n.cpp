#include "i18n.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string_view>
#include <unordered_map>

#include "platform/platform.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

// From the build (cmake/embed_locales.cmake): every resources/locales/<lang>/openhouse.po.
namespace lh::i18n::embedded {
struct Catalog {
  const char* language;
  const unsigned char* data;
  unsigned long size;
};
extern const Catalog kCatalogs[];
extern const unsigned long kCatalogCount;
}  // namespace lh::i18n::embedded

namespace lh::i18n {
namespace {

// ---- plural rules (by language; CLDR's integer rules) ----
int PluralIndex(const std::string& lang, long n) {
  const long a = n < 0 ? -n : n;
  if (lang == "ja" || lang == "ko" || lang.rfind("zh", 0) == 0 || lang == "vi" || lang == "th" || lang == "id") return 0;
  if (lang == "ru" || lang == "uk" || lang == "be") {
    if (a % 10 == 1 && a % 100 != 11) return 0;
    if (a % 10 >= 2 && a % 10 <= 4 && (a % 100 < 12 || a % 100 > 14)) return 1;
    return 2;
  }
  if (lang == "pl") {
    if (a == 1) return 0;
    if (a % 10 >= 2 && a % 10 <= 4 && (a % 100 < 12 || a % 100 > 14)) return 1;
    return 2;
  }
  if (lang == "cs" || lang == "sk") return a == 1 ? 0 : a >= 2 && a <= 4 ? 1 : 2;
  if (lang == "fr" || lang == "pt-BR") return a > 1 ? 1 : 0;
  if (lang == "tr") return a != 1 ? 1 : 0;
  return a != 1 ? 1 : 0;
}

// ---- .po ----
struct Entry {
  std::vector<std::string> forms;   // msgstr, or msgstr[0..n]
};
struct Catalog {
  std::string language, name;
  std::unordered_map<std::string, Entry> entries;   // key: msgid, or context \x04 msgid
};

std::string Unquote(std::string_view line) {
  const size_t a = line.find('"'), b = line.rfind('"');
  if (a == std::string_view::npos || b <= a) return {};
  std::string out;
  for (size_t i = a + 1; i < b; ++i) {
    char c = line[i];
    if (c == '\\' && i + 1 < b) {
      const char e = line[++i];
      c = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
    }
    out.push_back(c);
  }
  return out;
}

// Header field "Language: ru" and "X-Language-Name: Русский" (the picker shows it).
std::string HeaderField(const std::string& header, const std::string& field) {
  const size_t k = header.find(field + ":");
  if (k == std::string::npos) return {};
  size_t s = k + field.size() + 1;
  while (s < header.size() && header[s] == ' ') ++s;
  const size_t e = header.find('\n', s);
  return header.substr(s, e == std::string::npos ? std::string::npos : e - s);
}

// The printf conversions in a string, in order ("%s", "%.0f" -> 's', 'f'; "%%" left out).
std::string Conversions(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '%') continue;
    size_t j = i + 1;
    while (j < s.size() && std::strchr("-+#0123456789.*hlzjtL", s[j])) ++j;
    if (j >= s.size()) break;
    if (std::strchr("diouxXeEfFgGcsp", s[j])) out += s[j];  // "+% above": not a conversion we use
    i = j;
  }
  return out;
}

Catalog ParsePo(std::string_view text) {
  Catalog c;
  std::string ctx, id, plural, header;
  std::vector<std::string> forms;
  std::string* cur = nullptr;
  bool fuzzy = false, have = false, cformat = false;
  auto flush = [&] {
    if (have) {
      if (id.empty()) header = forms.empty() ? std::string() : forms[0];
      else if (!fuzzy && std::any_of(forms.begin(), forms.end(), [](const std::string& f) { return !f.empty(); })) {
        // A translation is a format string too: one with other conversions than the English (a translation
        // pasted in twice had twice the %s) read past the arguments and crashed. It's left out, the English shows.
        const std::string want = Conversions(id), wantPlural = plural.empty() ? want : Conversions(plural);
        const bool fits = !cformat || std::all_of(forms.begin(), forms.end(), [&](const std::string& f) {
          return f.empty() || Conversions(f) == want || Conversions(f) == wantPlural;
        });
        if (fits) c.entries[ctx.empty() ? id : ctx + '\x04' + id] = Entry{forms};
      }
    }
    ctx.clear(); id.clear(); plural.clear(); forms.clear();
    cur = nullptr; fuzzy = false; have = false; cformat = false;
  };
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string_view::npos) nl = text.size();
    std::string_view line = text.substr(pos, nl - pos);
    pos = nl + 1;
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
    if (line.empty()) continue;
    if (line[0] == '#') {
      if (line.rfind("#,", 0) == 0 && line.find("fuzzy") != std::string_view::npos) { if (have) flush(); fuzzy = true; }
      if (line.rfind("#,", 0) == 0 && line.find("c-format") != std::string_view::npos) { if (have) flush(); cformat = true; }
      continue;
    }
    if (line.rfind("msgctxt", 0) == 0) { if (have) flush(); have = true; ctx = Unquote(line); cur = &ctx; }
    else if (line.rfind("msgid_plural", 0) == 0) { plural = Unquote(line); cur = &plural; }
    else if (line.rfind("msgid", 0) == 0) {
      if (have && (!id.empty() || !forms.empty())) flush();   // (right after msgctxt: the same entry)
      have = true;
      id = Unquote(line);
      cur = &id;
    }
    else if (line.rfind("msgstr[", 0) == 0) {
      const size_t n = size_t(std::atoi(std::string(line.substr(7)).c_str()));
      if (forms.size() <= n) forms.resize(n + 1);
      forms[n] = Unquote(line);
      cur = &forms[n];
    } else if (line.rfind("msgstr", 0) == 0) { forms = {Unquote(line)}; cur = &forms[0]; }
    else if (line[0] == '"' && cur) *cur += Unquote(line);
  }
  flush();
  c.language = HeaderField(header, "Language");
  c.name = HeaderField(header, "X-Language-Name");
  return c;
}

// ---- state ----
struct Active {
  std::string language;     // "en" (no catalog), a catalog's, or "qps"
  const Catalog* catalog = nullptr;
};

std::mutex g_mutex;
std::vector<std::unique_ptr<Catalog>>& Catalogs() {
  static std::vector<std::unique_ptr<Catalog>> all = [] {
    std::vector<std::unique_ptr<Catalog>> out;
    for (unsigned long i = 0; i < embedded::kCatalogCount; ++i) {
      const auto& e = embedded::kCatalogs[i];
      // a language's files (common, overlay, installer...) make one catalog; the folder names the language
      Catalog part = ParsePo(std::string_view(reinterpret_cast<const char*>(e.data), e.size));
      Catalog* c = nullptr;
      for (auto& have : out) if (have->language == e.language) c = have.get();
      if (!c) {
        out.push_back(std::make_unique<Catalog>());
        c = out.back().get();
        c->language = e.language;
      }
      if (c->name.empty() || c->name == c->language) c->name = part.name.empty() ? c->language : part.name;
      for (auto& [k, v] : part.entries) c->entries.emplace(k, std::move(v));
    }
    return out;
  }();
  return all;
}
// Never freed: a pointer TR() handed out stays good across a language change.
std::atomic<Active*> g_active{nullptr};
std::string g_setting = "auto";
std::chrono::steady_clock::time_point g_nextCheck{};
std::filesystem::file_time_type g_fileTime{};
std::unordered_map<std::string, std::unique_ptr<std::string>> g_pseudo;   // qps: "[[text]]", kept

std::string SettingPath() { return lh::platform::ConfigDirectory() + "/language.txt"; }

std::string ReadSetting() {
  std::ifstream in(lh::platform::FsPath(SettingPath()));
  std::string s;
  in >> s;
  return s.empty() ? "auto" : s;
}

// The system's language as a catalog code: "ru_RU.UTF-8" / "ru-RU" -> "ru"; Chinese by script.
std::vector<std::string> SystemLanguages() {
  std::vector<std::string> raw;
#ifdef _WIN32
  ULONG count = 0, size = 0;
  if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) && size) {
    std::wstring buf(size, L'\0');
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buf.data(), &size))
      for (const wchar_t* p = buf.c_str(); *p; p += wcslen(p) + 1) raw.push_back(lh::platform::ToUtf8(p));
  }
#else
  for (const char* var : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"}) {
    const std::string v = lh::platform::Env(var);
    if (v.empty()) continue;
    std::stringstream ss(v);
    for (std::string part; std::getline(ss, part, ':');) if (!part.empty()) raw.push_back(part);
    if (std::string(var) != "LANGUAGE") break;
  }
#endif
  std::vector<std::string> out;
  for (std::string r : raw) {
    r = r.substr(0, r.find('.'));
    r = r.substr(0, r.find('@'));
    std::replace(r.begin(), r.end(), '_', '-');
    std::string lower = r;
    for (auto& ch : lower) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    if (lower == "c" || lower == "posix") continue;
    if (lower.rfind("zh", 0) == 0) {
      const bool hant = lower.find("hant") != std::string::npos || lower.find("-tw") != std::string::npos ||
                        lower.find("-hk") != std::string::npos || lower.find("-mo") != std::string::npos;
      out.push_back(hant ? "zh-Hant" : "zh-Hans");
      continue;
    }
    if (lower == "pt-br") { out.push_back("pt-BR"); continue; }
    out.push_back(lower.substr(0, lower.find('-')));
  }
  return out;
}

const Catalog* Find(const std::string& code) {
  for (const auto& c : Catalogs()) if (c->language == code) return c.get();
  return nullptr;
}

// Under the mutex.
void Apply(const std::string& setting) {
  auto* a = new Active;
  std::string want = lh::platform::Env("OPENHOUSE_LANGUAGE");
  if (want.empty()) want = setting;
  if (want == "qps") {
    a->language = "qps";
  } else if (want != "auto" && want != "en" && Find(want)) {
    a->language = want;
    a->catalog = Find(want);
  } else if (want == "auto") {
    a->language = "en";
    for (const auto& s : SystemLanguages()) {
      if (s == "en") break;
      if (const Catalog* c = Find(s)) { a->language = s; a->catalog = c; break; }
    }
  } else {
    a->language = "en";
  }
  g_setting = setting;
  g_active = a;   // the old one is kept (leaked): pointers into it may still be in use
}

const Active& Current() {
  Active* a = g_active.load();
  if (!a) {
    std::lock_guard l(g_mutex);
    if (!(a = g_active.load())) {
      std::error_code ec;
      g_fileTime = std::filesystem::last_write_time(lh::platform::FsPath(SettingPath()), ec);
      Apply(ReadSetting());
      a = g_active.load();
    }
  }
  return *a;
}

const char* Pseudo(const char* msgid) {
  std::lock_guard l(g_mutex);
  auto& s = g_pseudo[msgid];
  if (!s) s = std::make_unique<std::string>(std::string("[[") + msgid + "]]");
  return s->c_str();
}

const char* Lookup(const std::string& key, const char* fallback, int form) {
  const Active& a = Current();
  if (a.language == "qps") return Pseudo(fallback);
  if (!a.catalog) return fallback;
  const auto it = a.catalog->entries.find(key);
  if (it == a.catalog->entries.end() || it->second.forms.empty()) return fallback;
  const auto& f = it->second.forms;
  const std::string& s = size_t(form) < f.size() && !f[size_t(form)].empty() ? f[size_t(form)] : f[0];
  return s.empty() ? fallback : s.c_str();
}

}  // namespace

const char* Tr(const char* msgid) { return msgid && *msgid ? Lookup(msgid, msgid, 0) : msgid; }

const char* TrC(const char* context, const char* msgid) {
  if (!msgid || !*msgid) return msgid;
  return Lookup(std::string(context) + '\x04' + msgid, msgid, 0);
}

const char* TrN(const char* singular, const char* plural, long n) {
  const Active& a = Current();
  const char* english = n == 1 ? singular : plural;
  if (a.language == "qps") return Pseudo(english);
  if (!a.catalog) return english;
  return Lookup(singular, english, PluralIndex(a.language, n));
}

std::string Fmt(const char* format, ...) {
  va_list a, b;
  va_start(a, format);
  va_copy(b, a);
  const int n = std::vsnprintf(nullptr, 0, format, a);
  va_end(a);
  std::string out(n > 0 ? size_t(n) : 0, '\0');
  if (n > 0) std::vsnprintf(out.data(), out.size() + 1, format, b);
  va_end(b);
  return out;
}

std::string Language() { return Current().language; }

std::string Setting() {
  Current();
  std::lock_guard l(g_mutex);
  return g_setting;
}

bool SetSetting(const std::string& setting) {
  std::error_code ec;
  std::filesystem::create_directories(lh::platform::FsPath(lh::platform::ConfigDirectory()), ec);
  {
    std::ofstream out(lh::platform::FsPath(SettingPath()), std::ios::trunc);
    if (!(out << setting << "\n")) return false;
  }
  std::lock_guard l(g_mutex);
  g_fileTime = std::filesystem::last_write_time(lh::platform::FsPath(SettingPath()), ec);
  Apply(setting);
  return true;
}

std::vector<std::pair<std::string, std::string>> Available() {
  std::vector<std::pair<std::string, std::string>> out = {{"en", "English"}};
  for (const auto& c : Catalogs()) if (c->language != "en") out.push_back({c->language, c->name});
  std::sort(out.begin() + 1, out.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
  return out;
}

bool Poll() {
  const std::string before = Current().language;
  const auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard l(g_mutex);
    if (now < g_nextCheck) return false;
    g_nextCheck = now + std::chrono::seconds(1);
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(lh::platform::FsPath(SettingPath()), ec);
    if (ec || t == g_fileTime) return false;
    g_fileTime = t;
    const std::string s = ReadSetting();
    if (s == g_setting) return false;
    Apply(s);
  }
  return Current().language != before;
}

}  // namespace lh::i18n
