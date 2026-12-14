#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <filesystem>
#include <string>
#include <vector>
#include <cstdint>
#include "json.hpp"
namespace wing {
using json = nlohmann::json;
namespace fs = std::filesystem;
struct Outcome { bool ok = false; std::string message; json observed = json::object(); };
std::wstring widen(const std::string& text);
std::string narrow(const std::wstring& text);
std::string utc_now();
std::string new_id();
fs::path default_data_dir();
json read_json(const fs::path& path);
void atomic_json(const fs::path& path, const json& value);
void log_event(const fs::path& root, const std::string& event, const json& details);
}
