#include "wing/profiles.hpp"

#include <tlhelp32.h>
#include <algorithm>
#include <cctype>
#include <cwctype>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <cmath>

namespace wing {
namespace {
constexpr int kSchemaVersion = 1;

std::string lower_ascii(std::string value) {
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return value;
}

bool is_uuid(const std::string& value) {
    if (value.size() != 36 || value[8] != '-' || value[13] != '-' ||
        value[18] != '-' || value[23] != '-') return false;
    for (size_t i = 0; i < value.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) continue;
        const char c = value[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

bool json_unsigned(const json& value, uint64_t& out) {
    if (value.is_number_unsigned()) {
        out = value.get<uint64_t>();
        return true;
    }
    if (value.is_number_integer()) {
        const int64_t signed_value = value.get<int64_t>();
        if (signed_value < 0) return false;
        out = static_cast<uint64_t>(signed_value);
        return true;
    }
    return false;
}

bool has_schema_v1(const json& value) {
    if (!value.is_object() || !value.contains("schema_version")) return false;
    uint64_t version = 0;
    return json_unsigned(value.at("schema_version"), version) && version == kSchemaVersion;
}

bool scalar_or_null(const json& value) {
    return value.is_null() || value.is_string() || value.is_boolean() || value.is_number();
}

void require_known_keys(const json& object, std::initializer_list<const char*> allowed, const char* label) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        bool known = false;
        for (const char* key : allowed) {
            if (it.key() == key) { known = true; break; }
        }
        if (!known) throw std::runtime_error(std::string("Chave desconhecida em ") + label + ": " + it.key());
    }
}

void require_integer_or_null(const json& object, const char* key, uint64_t maximum,
                             bool must_be_positive = false) {
    if (!object.contains(key) || object.at(key).is_null()) return;
    uint64_t number = 0;
    if (!json_unsigned(object.at(key), number) || number > maximum || (must_be_positive && number == 0)) {
        throw std::runtime_error(std::string("Valor inteiro invalido em desired.") + key);
    }
}

void require_string_or_null(const json& object, const char* key) {
    if (!object.contains(key) || object.at(key).is_null()) return;
    if (!object.at(key).is_string()) throw std::runtime_error(std::string("Valor textual invalido em desired.") + key);
}

void validate_desired(const json& desired) {
    if (!desired.is_object()) throw std::runtime_error("As configuracoes desejadas devem ser um objeto JSON");
    require_known_keys(desired, {"display", "nvidia", "monitor", "icc"}, "desired");

    if (desired.contains("display") && !desired.at("display").is_null()) {
        const auto& display = desired.at("display");
        if (!display.is_object()) throw std::runtime_error("desired.display deve ser objeto ou null");
        require_known_keys(display, {"width", "height", "refresh_num", "refresh_den", "hdr"}, "desired.display");
        require_integer_or_null(display, "width", 16384, true);
        require_integer_or_null(display, "height", 16384, true);
        require_integer_or_null(display, "refresh_num", 1000000, true);
        require_integer_or_null(display, "refresh_den", 1000000, true);
        if (display.contains("hdr") && !display.at("hdr").is_null() && !display.at("hdr").is_boolean())
            throw std::runtime_error("desired.display.hdr deve ser booleano ou null");
    }

    if (desired.contains("nvidia") && !desired.at("nvidia").is_null()) {
        const auto& nvidia = desired.at("nvidia");
        if (!nvidia.is_object()) throw std::runtime_error("desired.nvidia deve ser objeto ou null");
        require_known_keys(nvidia, {"bpc", "format", "range"}, "desired.nvidia");
        if (nvidia.contains("bpc") && !nvidia.at("bpc").is_null()) {
            uint64_t bpc = 0;
            if (!json_unsigned(nvidia.at("bpc"), bpc) ||
                (bpc != 6 && bpc != 8 && bpc != 10 && bpc != 12 && bpc != 16))
                throw std::runtime_error("desired.nvidia.bpc deve ser 6, 8, 10, 12, 16 ou null");
        }
        require_string_or_null(nvidia, "format");
        require_string_or_null(nvidia, "range");
    }

    if (desired.contains("monitor") && !desired.at("monitor").is_null()) {
        const auto& monitor = desired.at("monitor");
        if (!monitor.is_object()) throw std::runtime_error("desired.monitor deve ser objeto ou null");
        require_known_keys(monitor, {
            "brightness", "contrast", "black_equalizer", "preset", "aspect_ratio", "sharpness",
            "professional_mode", "color_temperature", "gamma", "hue", "saturation", "blue_light",
            "adaptive_sync", "dual_mode", "overdrive", "game_assistance", "mprt", "hdr_mode",
            "rgb_light", "local_dimming", "kvm", "input_source", "language", "osd_position",
            "osd_timeout", "osd_transparency", "volume", "mute"
        }, "desired.monitor");
        static const char* numeric_fields[] = {
            "brightness", "contrast", "black_equalizer", "sharpness", "hue",
            "saturation", "blue_light", "volume", "osd_timeout", "osd_transparency"
        };
        for (const char* key : numeric_fields) {
            if (!monitor.contains(key) || monitor.at(key).is_null()) continue;
            uint64_t value = 0;
            if (!json_unsigned(monitor.at(key), value))
                throw std::runtime_error(std::string("desired.monitor.") + key + " deve ser inteiro ou null");
            if (value > 100)
                throw std::runtime_error(std::string("desired.monitor.") + key + " deve estar entre 0 e 100");
        }
        if (monitor.contains("gamma") && !monitor.at("gamma").is_null()) {
            const auto& gamma = monitor.at("gamma");
            if (!gamma.is_string() && !gamma.is_number())
                throw std::runtime_error("desired.monitor.gamma deve ser numero, texto de modo ou null");
            if (gamma.is_number() && !std::isfinite(gamma.get<double>()))
                throw std::runtime_error("desired.monitor.gamma deve ser finito");
        }
        static const char* scalar_fields[] = {
            "preset", "aspect_ratio", "professional_mode", "color_temperature",
            "adaptive_sync", "dual_mode", "overdrive", "game_assistance", "mprt",
            "hdr_mode", "local_dimming", "rgb_light", "kvm", "input_source", "language",
            "osd_position", "mute"
        };
        for (const char* key : scalar_fields) {
            if (monitor.contains(key) && !scalar_or_null(monitor.at(key)))
                throw std::runtime_error(std::string("desired.monitor.") + key + " deve ser escalar ou null");
        }
    }

    if (desired.contains("icc") && !desired.at("icc").is_null() && !desired.at("icc").is_string())
        throw std::runtime_error("desired.icc deve ser texto ou null");
}

json default_config() {
    return json{{"schema_version", kSchemaVersion}, {"automation", false},
                {"rules", json::array()}, {"selected_monitor_id", nullptr}};
}

void validate_config(const json& config) {
    if (!config.is_object()) throw std::runtime_error("config.json deve conter objeto JSON");
    if (!has_schema_v1(config))
        throw std::runtime_error("Versao de config.json nao suportada");
    if (!config.contains("automation") || !config.at("automation").is_boolean())
        throw std::runtime_error("config.automation deve ser booleano");
    if (!config.contains("rules") || !config.at("rules").is_array())
        throw std::runtime_error("config.rules deve ser uma lista");
    if (!config.contains("selected_monitor_id") ||
        (!config.at("selected_monitor_id").is_null() &&
         (!config.at("selected_monitor_id").is_string() || config.at("selected_monitor_id").get<std::string>().empty())))
        throw std::runtime_error("config.selected_monitor_id deve ser texto nao vazio ou null");
}

json profiles_document(const std::vector<Profile>& profiles) {
    json list = json::array();
    std::unordered_set<std::string> ids;
    for (const Profile& profile : profiles) {
        validate_profile(profile);
        if (!ids.insert(lower_ascii(profile.id)).second) throw std::runtime_error("IDs de perfil duplicados");
        list.push_back(profile);
    }
    return json{{"schema_version", kSchemaVersion}, {"profiles", std::move(list)}};
}

std::vector<Profile> parse_profiles_document(const json& document) {
    if (!has_schema_v1(document) ||
        !document.contains("profiles") || !document.at("profiles").is_array()) {
        throw std::runtime_error("Arquivo de perfis invalido ou versao nao suportada");
    }
    std::vector<Profile> parsed;
    parsed.reserve(document.at("profiles").size());
    std::unordered_set<std::string> ids;
    for (const auto& entry : document.at("profiles")) {
        Profile profile = entry.get<Profile>();
        validate_profile(profile);
        if (!ids.insert(lower_ascii(profile.id)).second) throw std::runtime_error("IDs de perfil duplicados");
        parsed.push_back(std::move(profile));
    }
    return parsed;
}

json read_with_backup(const fs::path& path) {
    try {
        return read_json(path);
    } catch (...) {
        fs::path backup = path;
        backup += L".bak";
        if (!fs::exists(backup)) throw;
        return read_json(backup);
    }
}

json normalize_document(const json& input) {
    if (input.is_object() && input.contains("profiles")) {
        // Validate the source envelope before the caller merges anything into its
        // existing store.
        (void)parse_profiles_document(input);
        return input;
    }
    Profile profile = input.get<Profile>();
    validate_profile(profile);
    return json{{"schema_version", kSchemaVersion}, {"profiles", json::array({profile})}};
}

std::wstring normalized_windows_path(const std::string& utf8) {
    if (utf8.empty()) return {};
    std::wstring value = widen(utf8);
    std::replace(value.begin(), value.end(), L'/', L'\\');
    fs::path path(value);
    return path.lexically_normal().wstring();
}

bool good_nvidia_status(const json& value) {
    if (!value.is_object() || !value.contains("status") || !value.at("status").is_string()) return false;
    const std::string status = lower_ascii(value.at("status").get<std::string>());
    return status == "ok" || status == "normal" || status == "supported" || status == "ready";
}

bool read_vcp_value(const json& monitor, int code, uint32_t& out) {
    if (!monitor.contains("vcp") || !monitor.at("vcp").is_object()) return false;
    const auto& vcp = monitor.at("vcp");
    auto it = vcp.end();
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string short_hex_key{digits[(code >> 4) & 0xF], digits[code & 0xF]};
    const std::string hex_key = "0x" + short_hex_key;
    for (const std::string& key : {hex_key, short_hex_key}) {
        it = vcp.find(key);
        if (it != vcp.end()) break;
    }
    if (it == vcp.end() || !it->is_object() || !it->contains("readable") ||
        !it->at("readable").is_boolean() || !it->at("readable").get<bool>() || !it->contains("current")) return false;
    uint64_t value = 0;
    if (!json_unsigned(it->at("current"), value) || value > std::numeric_limits<uint32_t>::max()) return false;
    if (!it->contains("maximum") || it->at("maximum").is_null()) return false;
    uint64_t maximum = 0;
    if (!json_unsigned(it->at("maximum"), maximum) || maximum > 100 || value > maximum) return false;
    out = static_cast<uint32_t>(value);
    return true;
}
}

void to_json(json& j, const Profile& profile) {
    j = json{{"schema_version", kSchemaVersion}, {"id", profile.id}, {"name", profile.name},
            {"monitor_id", profile.monitor_id}, {"desired", profile.desired},
            {"hotkey_mods", profile.hotkey_mods}, {"hotkey_vk", profile.hotkey_vk}};
}

void from_json(const json& j, Profile& profile) {
    if (!has_schema_v1(j))
        throw std::runtime_error("Perfil invalido ou versao nao suportada");
    auto required_string = [&](const char* key) -> std::string {
        if (!j.contains(key) || !j.at(key).is_string()) throw std::runtime_error(std::string("Perfil sem texto valido: ") + key);
        return j.at(key).get<std::string>();
    };
    profile.id = required_string("id");
    profile.name = required_string("name");
    profile.monitor_id = required_string("monitor_id");
    if (!j.contains("desired") || !j.at("desired").is_object()) throw std::runtime_error("Perfil sem desired valido");
    profile.desired = j.at("desired");

    auto read_u32 = [&](const char* key) -> uint32_t {
        if (!j.contains(key)) throw std::runtime_error(std::string("Perfil sem campo: ") + key);
        uint64_t number = 0;
        if (!json_unsigned(j.at(key), number) || number > std::numeric_limits<uint32_t>::max())
            throw std::runtime_error(std::string("Perfil com campo inteiro invalido: ") + key);
        return static_cast<uint32_t>(number);
    };
    profile.hotkey_mods = read_u32("hotkey_mods");
    profile.hotkey_vk = read_u32("hotkey_vk");
    validate_profile(profile);
}

void validate_profile(const Profile& profile) {
    if (!is_uuid(profile.id)) throw std::runtime_error("ID de perfil deve ser UUID");
    if (profile.name.empty()) throw std::runtime_error("Nome de perfil nao pode ficar vazio");
    if (profile.name.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::runtime_error("Nome de perfil nao pode conter apenas espacos");
    (void)widen(profile.name); // Reject malformed UTF-8 before it reaches disk or the UI.
    (void)widen(profile.monitor_id);
    validate_desired(profile.desired);
    constexpr uint32_t allowed_mods = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN | MOD_NOREPEAT;
    if ((profile.hotkey_mods & ~allowed_mods) != 0 || profile.hotkey_vk > 0xFFFF)
        throw std::runtime_error("Atalho de perfil invalido");
    if (profile.hotkey_vk == 0 && profile.hotkey_mods != 0)
        throw std::runtime_error("Atalho nao pode ter modificadores sem tecla");
}

std::vector<Profile> default_profiles() {
    const auto display = [](int width, int height, int refresh, bool hdr) {
        return json{{"width", width}, {"height", height}, {"refresh_num", refresh},
                    {"refresh_den", 1}, {"hdr", hdr}};
    };
    const auto nvidia = [](int bpc) {
        return json{{"bpc", bpc}, {"format", "RGB"}, {"range", "Full"}};
    };
    const auto monitor = [](const char* hdr_mode, json local_dimming, json black_equalizer) {
        return json{{"brightness", nullptr}, {"contrast", nullptr}, {"black_equalizer", black_equalizer},
                    {"preset", nullptr}, {"aspect_ratio", nullptr}, {"sharpness", nullptr},
                    {"professional_mode", nullptr}, {"color_temperature", nullptr},
                    {"gamma", nullptr}, {"hue", nullptr}, {"saturation", nullptr}, {"blue_light", nullptr},
                    {"adaptive_sync", nullptr}, {"dual_mode", nullptr}, {"overdrive", nullptr},
                    {"game_assistance", nullptr}, {"mprt", "Off"}, {"hdr_mode", hdr_mode},
                    {"local_dimming", std::move(local_dimming)}, {"rgb_light", nullptr},
                    {"kvm", nullptr}, {"input_source", nullptr}, {"language", nullptr},
                    {"osd_position", nullptr}, {"osd_timeout", nullptr}, {"osd_transparency", nullptr},
                    {"volume", nullptr}, {"mute", nullptr}};
    };

    std::vector<Profile> result;
    result.reserve(3);
    result.push_back(Profile{new_id(), "HDR", "",
        json{{"display", display(3840, 2160, 160, true)}, {"nvidia", nvidia(10)},
             {"monitor", monitor("DisplayHDR", nullptr, nullptr)}, {"icc", nullptr}}, 0, 0});
    result.push_back(Profile{new_id(), "SDR", "",
        json{{"display", display(3840, 2160, 160, false)}, {"nvidia", nvidia(10)},
             {"monitor", monitor("Off", "Off", nullptr)}, {"icc", nullptr}}, 0, 0});
    result.push_back(Profile{new_id(), "Competitivo", "",
        json{{"display", display(1920, 1080, 320, false)}, {"nvidia", nvidia(8)},
             {"monitor", monitor("Off", "Off", 50)}, {"icc", nullptr}}, 0, 0});
    for (const auto& profile : result) validate_profile(profile);
    return result;
}

ProfileStore::ProfileStore(fs::path root) : root_(std::move(root)), config_(default_config()) {}

void ProfileStore::load() {
    fs::create_directories(root_);
    const fs::path profiles_path = root_ / L"profiles.json";
    const fs::path config_path = root_ / L"config.json";

    std::vector<Profile> loaded_profiles;
    json loaded_config;
    const bool profiles_exist = fs::exists(profiles_path);
    const bool profiles_backup_exists = fs::exists(fs::path(profiles_path.wstring() + L".bak"));
    const bool config_exists = fs::exists(config_path);
    const bool config_backup_exists = fs::exists(fs::path(config_path.wstring() + L".bak"));

    if (profiles_exist || profiles_backup_exists) loaded_profiles = parse_profiles_document(read_with_backup(profiles_path));
    else loaded_profiles = default_profiles();
    if (config_exists || config_backup_exists) {
        loaded_config = read_with_backup(config_path);
        validate_config(loaded_config);
    } else {
        loaded_config = default_config();
    }

    // Publish recovered state only after both files pass validation.
    profiles_ = std::move(loaded_profiles);
    config_ = std::move(loaded_config);
    if (!profiles_exist && !profiles_backup_exists) atomic_json(profiles_path, profiles_document(profiles_));
    if (!config_exists && !config_backup_exists) atomic_json(config_path, config_);
}

void ProfileStore::save() {
    const json profile_doc = profiles_document(profiles_);
    validate_config(config_);
    atomic_json(root_ / L"profiles.json", profile_doc);
    atomic_json(root_ / L"config.json", config_);
}

Profile* ProfileStore::find(const std::string& id) {
    auto it = std::find_if(profiles_.begin(), profiles_.end(), [&](const Profile& p) { return p.id == id; });
    return it == profiles_.end() ? nullptr : &*it;
}

const Profile* ProfileStore::find(const std::string& id) const {
    auto it = std::find_if(profiles_.begin(), profiles_.end(), [&](const Profile& p) { return p.id == id; });
    return it == profiles_.end() ? nullptr : &*it;
}

Profile& ProfileStore::add(std::string name, json desired, std::string monitor_id) {
    Profile profile{new_id(), std::move(name), std::move(monitor_id), std::move(desired), 0, 0};
    validate_profile(profile);
    auto candidate = profiles_;
    candidate.push_back(std::move(profile));
    const json document = profiles_document(candidate);
    atomic_json(root_ / L"profiles.json", document);
    profiles_ = std::move(candidate);
    return profiles_.back();
}

Profile& ProfileStore::duplicate(const std::string& id) {
    const Profile* original = find(id);
    if (!original) throw std::runtime_error("Perfil nao encontrado");
    Profile copy = *original;
    copy.id = new_id();
    copy.name += " (copia)";
    copy.hotkey_mods = 0;
    copy.hotkey_vk = 0;
    validate_profile(copy);
    auto candidate = profiles_;
    candidate.push_back(std::move(copy));
    const json document = profiles_document(candidate);
    atomic_json(root_ / L"profiles.json", document);
    profiles_ = std::move(candidate);
    return profiles_.back();
}

void ProfileStore::update(const Profile& profile) {
    const auto it = std::find_if(profiles_.begin(), profiles_.end(), [&](const Profile& p) { return p.id == profile.id; });
    if (it == profiles_.end()) throw std::runtime_error("Perfil nao encontrado");
    validate_profile(profile);
    auto candidate = profiles_;
    candidate[static_cast<size_t>(std::distance(profiles_.begin(), it))] = profile;
    const json document = profiles_document(candidate);
    atomic_json(root_ / L"profiles.json", document);
    profiles_ = std::move(candidate);
}

void ProfileStore::erase(const std::string& id) {
    auto candidate = profiles_;
    const auto old_size = candidate.size();
    candidate.erase(std::remove_if(candidate.begin(), candidate.end(), [&](const Profile& p) { return p.id == id; }), candidate.end());
    if (candidate.size() == old_size) throw std::runtime_error("Perfil nao encontrado");
    const json document = profiles_document(candidate);
    const json original_document = profiles_document(profiles_);
    json next_config = config_;
    auto& rules = next_config.at("rules");
    const size_t old_rule_count = rules.size();
    rules.erase(std::remove_if(rules.begin(), rules.end(), [&](const json& rule) {
        return rule.is_object() && rule.contains("profile_id") && rule.at("profile_id").is_string() &&
               rule.at("profile_id").get<std::string>() == id;
    }), rules.end());
    const bool removed_rules = rules.size() != old_rule_count;
    validate_config(next_config);

    const fs::path profiles_path = root_ / L"profiles.json";
    atomic_json(profiles_path, document);
    if (removed_rules) {
        try {
            atomic_json(root_ / L"config.json", next_config);
        } catch (const std::exception& config_error) {
            try {
                atomic_json(profiles_path, original_document);
            } catch (const std::exception& rollback_error) {
                throw std::runtime_error(std::string("Falha ao remover regras do perfil excluido e ao restaurar profiles.json: ") +
                                         config_error.what() + "; " + rollback_error.what());
            }
            throw;
        }
    }
    profiles_ = std::move(candidate);
    config_ = std::move(next_config);
}

void ProfileStore::import_file(const fs::path& path) {
    const json source = read_json(path);
    const json normalized = normalize_document(source);
    const auto imports = parse_profiles_document(normalized);

    auto candidate = profiles_;
    std::unordered_set<std::string> ids;
    for (const auto& profile : candidate) ids.insert(lower_ascii(profile.id));
    for (const auto& profile : imports) {
        if (!ids.insert(lower_ascii(profile.id)).second) throw std::runtime_error("O arquivo contem ID duplicado ou ja existente");
        candidate.push_back(profile);
    }

    // Validate the complete merged state before touching either memory or disk.
    const json document = profiles_document(candidate);
    atomic_json(root_ / L"profiles.json", document);
    profiles_ = std::move(candidate);
}

void ProfileStore::export_file(const fs::path& path, const std::string& id) const {
    std::vector<Profile> selected;
    if (id.empty()) {
        selected = profiles_;
    } else {
        const Profile* profile = find(id);
        if (!profile) throw std::runtime_error("Perfil nao encontrado");
        selected.push_back(*profile);
    }
    atomic_json(path, profiles_document(selected));
}

std::string select_rule(const json& rules, const std::vector<std::string>& running_paths) {
    if (!rules.is_array() || running_paths.empty()) return {};
    std::vector<std::wstring> running;
    running.reserve(running_paths.size());
    for (const auto& path : running_paths) {
        try {
            std::wstring normalized = normalized_windows_path(path);
            if (!normalized.empty()) running.push_back(std::move(normalized));
        } catch (...) {
            // A malformed path from one process should not suppress other rules.
        }
    }
    if (running.empty()) return {};

    for (const auto& rule : rules) {
        if (!rule.is_object() || !rule.contains("enabled") || !rule.at("enabled").is_boolean() ||
            !rule.at("enabled").get<bool>() || !rule.contains("profile_id") ||
            !rule.at("profile_id").is_string()) continue;
        const std::string profile_id = rule.at("profile_id").get<std::string>();
        if (!is_uuid(profile_id)) continue;
        bool malformed = false;
        std::vector<std::wstring> executables;
        json executable_list;
        if (rule.contains("executables") && rule.at("executables").is_array()) {
            executable_list = rule.at("executables");
        } else if (rule.contains("executable") && rule.at("executable").is_string()) {
            executable_list = json::array({rule.at("executable")});
        } else {
            continue;
        }
        for (const auto& executable : executable_list) {
            if (!executable.is_string() || executable.get<std::string>().empty()) {
                malformed = true;
                break;
            }
            try {
                std::wstring normalized = normalized_windows_path(executable.get<std::string>());
                if (normalized.empty()) { malformed = true; break; }
                executables.push_back(std::move(normalized));
            } catch (...) {
                malformed = true;
                break;
            }
        }
        if (malformed || executables.empty()) continue;
        for (const auto& executable : executables) {
            for (const auto& process : running) {
                if (CompareStringOrdinal(executable.data(), static_cast<int>(executable.size()),
                                         process.data(), static_cast<int>(process.size()), TRUE) == CSTR_EQUAL)
                    return profile_id;
            }
        }
    }
    return {};
}

std::vector<std::string> running_executables() {
    std::vector<std::string> result;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) throw std::runtime_error("Nao foi possivel enumerar processos");
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process) continue;
            std::wstring full_path(32768, L'\0');
            DWORD length = static_cast<DWORD>(full_path.size());
            if (QueryFullProcessImageNameW(process, 0, full_path.data(), &length)) {
                full_path.resize(length);
                try {
                    const std::string path = narrow(full_path);
                    bool duplicate = false;
                    const std::wstring normalized = normalized_windows_path(path);
                    for (const auto& existing : result) {
                        try {
                            const std::wstring other = normalized_windows_path(existing);
                            if (CompareStringOrdinal(normalized.data(), static_cast<int>(normalized.size()),
                                                     other.data(), static_cast<int>(other.size()), TRUE) == CSTR_EQUAL) {
                                duplicate = true;
                                break;
                            }
                        } catch (...) {}
                    }
                    if (!duplicate) result.push_back(path);
                } catch (...) {}
            }
            CloseHandle(process);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        const std::wstring left = normalized_windows_path(a);
        const std::wstring right = normalized_windows_path(b);
        return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                                    right.data(), static_cast<int>(right.size()), TRUE) == CSTR_LESS_THAN;
    });
    return result;
}

json captured_settings(const json& monitor) {
    json display = json::object();
    json nvidia = json::object();
    json osd = json::object();
    json result = json::object();

    if (monitor.is_object() && monitor.contains("display") && monitor.at("display").is_object()) {
        const auto& source = monitor.at("display");
        for (const char* key : {"width", "height", "refresh_num", "refresh_den"}) {
            if (source.contains(key)) {
                uint64_t value = 0;
                if (json_unsigned(source.at(key), value) && value <= std::numeric_limits<uint32_t>::max()) display[key] = value;
            }
        }
        display["hdr"] = source.contains("hdr") && source.at("hdr").is_boolean() ? source.at("hdr") : json(nullptr);
    } else {
        display = json{{"hdr", nullptr}};
    }
    result["display"] = std::move(display);

    if (monitor.is_object() && monitor.contains("nvidia") && good_nvidia_status(monitor.at("nvidia"))) {
        const auto& source = monitor.at("nvidia");
        if (source.contains("bpc")) {
            uint64_t value = 0;
            if (json_unsigned(source.at("bpc"), value) && value >= 6 && value <= 16) nvidia["bpc"] = value;
        }
        for (const char* key : {"format", "range"}) {
            if (source.contains(key) && source.at(key).is_string()) nvidia[key] = source.at(key);
        }
        if (!nvidia.empty()) result["nvidia"] = std::move(nvidia);
    }

    uint32_t value = 0;
    if (monitor.is_object() && read_vcp_value(monitor, 0x10, value)) osd["brightness"] = value;
    if (monitor.is_object() && read_vcp_value(monitor, 0x12, value)) osd["contrast"] = value;
    result["monitor"] = std::move(osd);
    result["icc"] = nullptr; // Preserve the current Windows ICC assignment.
    return result;
}
}
