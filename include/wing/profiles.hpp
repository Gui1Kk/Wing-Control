#pragma once
#include "common.hpp"
namespace wing {
struct Profile {
 std::string id, name, monitor_id;
 json desired = json::object();
 uint32_t hotkey_mods = 0, hotkey_vk = 0;
};
void to_json(json& j, const Profile& p);
void from_json(const json& j, Profile& p);
void validate_profile(const Profile& p);
std::vector<Profile> default_profiles();
class ProfileStore {
 fs::path root_;
 std::vector<Profile> profiles_;
 json config_ = json::object();
public:
 explicit ProfileStore(fs::path root = default_data_dir());
 void load();
 void save();
 const std::vector<Profile>& profiles() const { return profiles_; }
 Profile* find(const std::string& id);
 const Profile* find(const std::string& id) const;
 Profile& add(std::string name, json desired = json::object(), std::string monitor_id = {});
 Profile& duplicate(const std::string& id);
 void update(const Profile& p);
 void erase(const std::string& id);
 void import_file(const fs::path& path);
 void export_file(const fs::path& path, const std::string& id = {}) const;
 json& config() { return config_; }
 const json& config() const { return config_; }
 const fs::path& root() const { return root_; }
};
// Exact executable paths, first matching enabled rule wins.
std::string select_rule(const json& rules, const std::vector<std::string>& running_paths);
std::vector<std::string> running_executables();
json captured_settings(const json& monitor);
}
