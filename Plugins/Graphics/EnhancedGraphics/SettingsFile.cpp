// plugins\EnhancedGraphics.toml as the panel uses it: each [settings.<Key>] table has a `default` line and, when the
// player chose something else, a `value` line (RoPlugin.h). Only those lines are read and written; the rest of the
// file is kept byte for byte.
#include "Settings.h"

#include "RoPlugin.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace enhanced {
  namespace {
    std::string FilePath() {
      HMODULE module = nullptr;
      char path[MAX_PATH];
      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<const char*>(&g_settings), &module)) {
        return {};
      }
      const DWORD length = GetModuleFileNameA(module, path, MAX_PATH);
      if (length < 4 || length >= MAX_PATH) return {};
      return std::string(path, length - 3) + "toml";  // <Name>.dll -> <Name>.toml
    }

    // The file's lines without their '\n'; a '\r' stays, so the file is written back with its own line endings.
    bool ReadLines(const std::string& path, std::vector<std::string>& lines) {
      std::FILE* file = std::fopen(path.c_str(), "rb");
      if (!file) return false;
      std::string text;
      char buffer[4096];
      for (std::size_t read; (read = std::fread(buffer, 1, sizeof(buffer), file)) > 0;) text.append(buffer, read);
      std::fclose(file);
      for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = text.find('\n', start);
        lines.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
      }
      return true;
    }

    // The setting whose table a "[...]" line opens, -1 for any other table ([settings.Grade.choices] included).
    int Table(const std::string& line) {
      for (int i = 0; i < kSettingCount; ++i) {
        const std::string header = std::string("[settings.") + kSettingInfo[i].key + "]";
        if (line.compare(0, header.size(), header) == 0) return i;
      }
      return -1;
    }

    // The text after `<name> =` when the line assigns `name`, else null.
    const char* Assigned(const std::string& line, const char* name) {
      const std::size_t length = std::strlen(name);
      if (line.compare(0, length, name) != 0) return nullptr;
      const char* rest = line.c_str() + length;
      while (*rest == ' ') ++rest;
      if (*rest != '=') return nullptr;
      ++rest;
      while (*rest == ' ') ++rest;
      return rest;
    }

    std::string Formatted(int index) {
      const SettingInfo& info = kSettingInfo[index];
      const float value = GetSetting(g_settings, index);
      if (info.kind == Kind::Toggle) return value != 0.0f ? "true" : "false";
      if (info.kind == Kind::Choice) return std::string("\"") + info.names[static_cast<int>(value)] + "\"";
      char text[32];
      std::snprintf(text, sizeof(text), "%.2f", value);
      return text;
    }
  }

  bool DefaultSettings(Settings& settings) {
    std::vector<std::string> lines;
    if (!ReadLines(FilePath(), lines)) return false;
    int table = -1, found = 0;
    for (const std::string& line : lines) {
      if (!line.empty() && line[0] == '[') {
        table = Table(line);
        continue;
      }
      const char* text = table < 0 ? nullptr : Assigned(line, "default");
      if (!text) continue;
      const SettingInfo& info = kSettingInfo[table];
      float value = 0.0f;
      if (info.kind == Kind::Amount) {
        value = static_cast<float>(std::atof(text));
      } else if (info.kind == Kind::Toggle) {
        value = std::strncmp(text, "true", 4) == 0 ? 1.0f : 0.0f;
      } else {
        for (int choice = 0; choice < info.count; ++choice) {
          const std::size_t length = std::strlen(info.names[choice]);
          if (text[0] == '"' && std::strncmp(text + 1, info.names[choice], length) == 0 && text[1 + length] == '"') value = static_cast<float>(choice);
        }
      }
      SetSetting(settings, table, value);
      ++found;
    }
    return found == kSettingCount;
  }

  bool SaveSettings() {
    const std::string path = FilePath();
    std::vector<std::string> lines;
    if (!ReadLines(path, lines)) return false;
    std::string output;
    int table = -1;
    // Every line is written whole, so the file ends with a line break whether or not it did.
    for (const std::string& line : lines) {
      if (!line.empty() && line[0] == '[') table = Table(line);
      if (table >= 0 && Assigned(line, "value")) continue;  // replaced below
      output += line;
      output += '\n';
      if (table >= 0 && Assigned(line, "default")) {
        output += "value = " + Formatted(table);
        if (line.back() == '\r') output += '\r';
        output += '\n';
      }
    }
    // Written beside the file, then swapped in: the file is never seen half written.
    const std::string temporary = path + ".tmp";
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (!file) return false;
    const bool written = std::fwrite(output.data(), 1, output.size(), file) == output.size();
    if (std::fclose(file) != 0 || !written || !MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
      DeleteFileA(temporary.c_str());
      return false;
    }
    return true;
  }
}
