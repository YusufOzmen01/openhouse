#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// Every c-format translation has the same printf conversions as its English, in the same order: a translation
// with more (one pasted in twice) read past the arguments and crashed the program that showed it.
namespace {

std::string Conversions(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '%') continue;
    size_t j = i + 1;
    while (j < s.size() && std::string("-+#0123456789.*hlzjtL").find(s[j]) != std::string::npos) ++j;
    if (j >= s.size()) break;
    if (std::string("diouxXeEfFgGcsp").find(s[j]) != std::string::npos) out += s[j];  // "+% above": not one we use
    i = j;
  }
  return out;
}

std::string Unquote(const std::string& line) {
  const auto a = line.find('"'), b = line.rfind('"');
  return a == std::string::npos || b <= a ? std::string() : line.substr(a + 1, b - a - 1);
}

TEST(Locales, TranslationsKeepTheirFormatConversions) {
  namespace fs = std::filesystem;
  int checked = 0;
  for (const auto& dir : fs::directory_iterator(LH_LOCALES_DIR)) {
    if (!dir.is_directory()) continue;
    for (const auto& file : fs::directory_iterator(dir.path())) {
      if (file.path().extension() != ".po") continue;
      std::ifstream in(file.path());
      std::stringstream all;
      all << in.rdbuf();
      // entries are separated by blank lines
      std::string text = all.str(), block;
      size_t pos = 0;
      while (pos < text.size()) {
        size_t end = text.find("\n\n", pos);
        if (end == std::string::npos) end = text.size();
        block = text.substr(pos, end - pos);
        pos = end + 2;
        if (block.find("c-format") == std::string::npos) continue;
        std::istringstream lines(block);
        std::string line, id, plural, *cur = nullptr;
        std::vector<std::string> forms;
        while (std::getline(lines, line)) {
          if (line.rfind("msgid_plural", 0) == 0) plural = Unquote(line), cur = &plural;
          else if (line.rfind("msgid", 0) == 0) id = Unquote(line), cur = &id;
          else if (line.rfind("msgstr", 0) == 0) forms.push_back(Unquote(line)), cur = &forms.back();
          else if (!line.empty() && line[0] == '"' && cur) *cur += Unquote(line);
        }
        if (id.empty()) continue;
        const std::string want = Conversions(id), wantPlural = plural.empty() ? want : Conversions(plural);
        for (const auto& f : forms) {
          if (f.empty()) continue;
          ++checked;
          const std::string got = Conversions(f);
          EXPECT_TRUE(got == want || got == wantPlural) << file.path().string() << ": \"" << id << "\" -> \"" << f << "\"";
        }
      }
    }
  }
  EXPECT_GT(checked, 100);
}

}  // namespace
