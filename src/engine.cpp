#include "wing/engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cwchar>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace wing {
namespace {

constexpr wchar_t kApplyMutexName[] = L"Local\\WingControl.ApplyEngine.v1";
constexpr DWORD kMutexWaitMs = 10000;
constexpr ULONGLONG kConfirmationMs = 20000;
constexpr ULONGLONG kWatchdogPollMs = 150;

struct MutexGuard {
    HANDLE handle = nullptr;
    bool acquired = false;
    bool abandoned = false;

    explicit MutexGuard(DWORD timeout_ms = kMutexWaitMs) {
        handle = CreateMutexW(nullptr, FALSE, kApplyMutexName);
        if (!handle) return;
        const DWORD wait = WaitForSingleObject(handle, timeout_ms);
        acquired = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
        abandoned = wait == WAIT_ABANDONED;
        if (!acquired && wait == WAIT_FAILED) {
            CloseHandle(handle);
            handle = nullptr;
        }
    }

    ~MutexGuard() {
        if (handle) {
            if (acquired) ReleaseMutex(handle);
            CloseHandle(handle);
        }
    }

    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;
};

struct VcpChange {
    std::string name;
    int code = -1;
    uint32_t desired = 0;
    uint32_t current = 0;
    bool dual_mode = false;
};

struct PreparedApply {
    json report = json::object();
    json display_mode = json::object();
    json nvidia = json::object();
    std::vector<VcpChange> vcp;
    bool mode_requested = false;
    bool mode_changed = false;
    bool mode_requires_revalidation = false;
    bool hdr_requested = false;
    bool hdr_target = false;
    bool hdr_current = false;
    bool hdr_known = false;
    bool valid = false;
};

std::string lower_ascii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

std::string normalized_name(std::string text) {
    text = lower_ascii(std::move(text));
    for (char& c : text) {
        if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
    }
    while (text.find("__") != std::string::npos) {
        text.replace(text.find("__"), 2, "_");
    }
    if (!text.empty() && text.front() == '_') text.erase(text.begin());
    if (!text.empty() && text.back() == '_') text.pop_back();
    return text;
}

std::optional<int64_t> integer_value(const json& value) {
    if (value.is_number_unsigned()) {
        const uint64_t number = value.get<uint64_t>();
        if (number > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return std::nullopt;
        return static_cast<int64_t>(number);
    }
    if (!value.is_number_integer()) return std::nullopt;
    return value.get<int64_t>();
}

std::optional<uint64_t> uint64_t_value(const json& value) {
    if (value.is_number_unsigned()) return value.get<uint64_t>();
    if (!value.is_number_integer()) return std::nullopt;
    const int64_t number = value.get<int64_t>();
    if (number < 0) return std::nullopt;
    return static_cast<uint64_t>(number);
}

std::optional<uint32_t> uint32_value(const json& value) {
    const auto number = integer_value(value);
    if (!number || *number < 0 || static_cast<uint64_t>(*number) > std::numeric_limits<uint32_t>::max()) return std::nullopt;
    return static_cast<uint32_t>(*number);
}

std::optional<bool> bool_value(const json& value) {
    if (!value.is_boolean()) return std::nullopt;
    return value.get<bool>();
}

bool equal_setting(const json& a, const json& b) {
    if (a.is_number() && b.is_number()) return a == b;
    if (a.is_string() && b.is_string()) return lower_ascii(a.get<std::string>()) == lower_ascii(b.get<std::string>());
    return a == b;
}

std::string hex_code(int code) {
    std::ostringstream out;
    out << std::uppercase << std::hex << code;
    return out.str();
}

const json* find_vcp_entry(const json& monitor, int code) {
    if (!monitor.is_object() || !monitor.contains("vcp") || !monitor["vcp"].is_object()) return nullptr;
    const json& vcp = monitor["vcp"];
    const std::string hex = hex_code(code);
    const std::array<std::string, 4> keys = { hex, "0x" + hex, lower_ascii(hex), "0x" + lower_ascii(hex) };
    for (const auto& key : keys) {
        const auto it = vcp.find(key);
        if (it != vcp.end()) return &(*it);
    }
    return nullptr;
}

std::optional<uint32_t> read_vcp_current(const json& monitor, int code) {
    const json* entry = find_vcp_entry(monitor, code);
    if (!entry || !entry->is_object()) return std::nullopt;
    const auto readable = entry->find("readable");
    if (readable == entry->end() || !readable->is_boolean() || !readable->get<bool>()) return std::nullopt;
    const auto current = entry->find("current");
    if (current == entry->end()) return std::nullopt;
    return uint32_value(*current);
}

std::optional<uint32_t> mapped_vcp_value(const json& mapping, const json& requested, std::string& error) {
    if (!mapping.is_object()) {
        error = "mapping must be an object";
        return std::nullopt;
    }

    const json* values = nullptr;
    const auto values_it = mapping.find("values");
    if (values_it != mapping.end() && !values_it->is_null()) {
        if (!values_it->is_object()) {
            error = "mapping values must be an object";
            return std::nullopt;
        }
        values = &(*values_it);
    }

    std::optional<uint32_t> result;
    if (requested.is_string()) {
        if (!values) {
            error = "enum value has no validated values map";
            return std::nullopt;
        }
        const auto it = values->find(requested.get<std::string>());
        if (it == values->end()) {
            error = "requested enum value is absent from mapping";
            return std::nullopt;
        }
        result = uint32_value(*it);
        if (!result) {
            error = "mapped enum value must be an unsigned 32-bit integer";
            return std::nullopt;
        }
    } else {
        result = uint32_value(requested);
        if (!result) {
            error = "VCP value must be an enum string or unsigned integer";
            return std::nullopt;
        }
        if (values && !values->empty()) {
            bool found = false;
            for (auto it = values->begin(); it != values->end(); ++it) {
                const auto candidate = uint32_value(it.value());
                if (candidate && *candidate == *result) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                error = "numeric value is absent from mapping values";
                return std::nullopt;
            }
        } else {
            const auto minimum = mapping.find("minimum");
            const auto maximum = mapping.find("maximum");
            if (minimum == mapping.end() || maximum == mapping.end()) {
                error = "continuous mapping requires minimum and maximum";
                return std::nullopt;
            }
            const auto min_value = uint32_value(*minimum);
            const auto max_value = uint32_value(*maximum);
            if (!min_value || !max_value || *min_value > *max_value || *result < *min_value || *result > *max_value) {
                error = "requested value is outside the validated mapping range";
                return std::nullopt;
            }
        }
    }

    const auto minimum = mapping.find("minimum");
    const auto maximum = mapping.find("maximum");
    if (minimum != mapping.end() && !minimum->is_null()) {
        const auto min_value = uint32_value(*minimum);
        if (!min_value || *result < *min_value) {
            error = "mapped value is below minimum";
            return std::nullopt;
        }
    }
    if (maximum != mapping.end() && !maximum->is_null()) {
        const auto max_value = uint32_value(*maximum);
        if (!max_value || *result > *max_value) {
            error = "mapped value is above maximum";
            return std::nullopt;
        }
    }
    return result;
}

bool is_blocked_control(const std::string& raw_name, const json& requested, std::string& reason) {
    const std::string name = normalized_name(raw_name);
    const auto has_token = [&](const std::string& token) {
        return name == token || name.rfind(token + "_", 0) == 0 || name.find("_" + token + "_") != std::string::npos ||
               (name.size() > token.size() && name.compare(name.size() - token.size(), token.size(), token) == 0 && name[name.size() - token.size() - 1] == '_');
    };
    if (has_token("input") || has_token("kvm") || has_token("power") || has_token("reset") || has_token("firmware")) {
        reason = "este controle está reservado para uma ação guiada ou manual futura";
        return true;
    }
    if (name == "ddc" || name == "ddc_ci" || name == "ddcci" || name == "ddc_ci_enabled" || name == "ddcci_enabled") {
        const bool off = (requested.is_boolean() && !requested.get<bool>()) ||
                         (requested.is_number() && requested == 0) ||
                         (requested.is_string() && (lower_ascii(requested.get<std::string>()) == "off" ||
                                                   lower_ascii(requested.get<std::string>()) == "disabled" ||
                                                   lower_ascii(requested.get<std::string>()) == "disable" ||
                                                   lower_ascii(requested.get<std::string>()) == "false"));
        if (off) {
            reason = "perfis não podem desativar DDC/CI";
            return true;
        }
    }
    return false;
}

bool is_blocked_vcp_code(int code, std::string& reason) {
    if (code == 0x04) {
        reason = "o comando VCP de restauração de fábrica nunca pode ser aplicado por um perfil";
        return true;
    }
    if (code == 0x60) {
        reason = "a seleção de entrada VCP está reservada para uma ação guiada ou manual futura";
        return true;
    }
    if (code == 0xD6) {
        reason = "perfis não podem alterar o modo de energia VCP";
        return true;
    }
    return false;
}

struct MappingEvidence {
    int code = -1;
    std::vector<uint32_t> values;
    std::string error;
    bool valid = false;
};

MappingEvidence validate_mapping_evidence(const std::string& control_name, const json& mapping) {
    MappingEvidence result;
    const auto code_it = mapping.is_object() ? mapping.find("code") : json::const_iterator{};
    const auto parsed_code = mapping.is_object() && code_it != mapping.end() ? integer_value(*code_it) : std::nullopt;
    if (!parsed_code || *parsed_code < 1 || *parsed_code > 255) {
        result.error = "o código VCP precisa estar entre 1 e 255";
        return result;
    }
    result.code = static_cast<int>(*parsed_code);
    std::string blocked_reason;
    if (is_blocked_control(control_name, json("probe"), blocked_reason) || is_blocked_vcp_code(result.code, blocked_reason)) {
        result.error = blocked_reason;
        return result;
    }
    const auto observations_it = mapping.find("observations");
    if (observations_it == mapping.end() || !observations_it->is_array() || observations_it->size() < 2) {
        result.error = "são necessárias ao menos duas observações independentes";
        return result;
    }

    std::set<std::string> timestamps;
    std::vector<std::pair<std::set<uint32_t>, std::string>> observations;
    for (const auto& observation : *observations_it) {
        if (!observation.is_object()) {
            result.error = "cada observação precisa ser um objeto";
            return result;
        }
        const auto obs_code_it = observation.find("code");
        const auto obs_code = obs_code_it == observation.end() ? std::nullopt : integer_value(*obs_code_it);
        const auto before_it = observation.find("before");
        const auto after_it = observation.find("after");
        const auto before = before_it == observation.end() ? std::nullopt : uint32_value(*before_it);
        const auto after = after_it == observation.end() ? std::nullopt : uint32_value(*after_it);
        const auto time_it = observation.find("utc");
        const auto physical_it = observation.find("physical_confirmation");
        if (!obs_code || *obs_code != result.code || !before || !after || *before == *after ||
            time_it == observation.end() || !time_it->is_string() || time_it->get<std::string>().empty() ||
            physical_it == observation.end() || !physical_it->is_boolean() || !physical_it->get<bool>()) {
            result.error = "observação precisa confirmar fisicamente o mesmo código e registrar uma mudança válida";
            return result;
        }
        timestamps.insert(time_it->get<std::string>());
        observations.push_back({ { *before, *after }, time_it->get<std::string>() });
    }
    if (timestamps.size() < 2) {
        result.error = "as observações precisam ter horários distintos";
        return result;
    }
    if (observations.size() < 2 || observations[observations.size() - 1].first.size() != 2 ||
        observations[observations.size() - 1].first != observations[observations.size() - 2].first ||
        observations[observations.size() - 1].second == observations[observations.size() - 2].second) {
        result.error = "as duas observações mais recentes precisam repetir o mesmo par A/B em momentos distintos";
        return result;
    }
    const std::set<uint32_t> observed_values = observations.back().first;

    const auto values_it = mapping.find("values");
    if (values_it == mapping.end() || !values_it->is_object() || values_it->empty()) {
        result.error = "o mapeamento precisa associar rótulos aos dois valores observados";
        return result;
    }
    std::set<uint32_t> mapped_values;
    for (auto it = values_it->begin(); it != values_it->end(); ++it) {
        const auto value = uint32_value(it.value());
        if (!value) {
            result.error = "os valores mapeados precisam ser inteiros sem sinal";
            return result;
        }
        mapped_values.insert(*value);
    }
    if (!std::includes(mapped_values.begin(), mapped_values.end(), observed_values.begin(), observed_values.end())) {
        result.error = "os valores do último par observado precisam existir no mapa do controle";
        return result;
    }
    for (uint32_t value : observed_values) result.values.push_back(value);
    std::sort(result.values.begin(), result.values.end());
    result.valid = true;
    return result;
}

bool monitor_id_matches(const json& monitor, const std::string& id) {
    return monitor.is_object() && monitor.contains("id") && monitor["id"].is_string() && monitor["id"].get<std::string>() == id;
}

json monitors_from_probe(const json& probe) {
    if (probe.is_array()) return probe;
    if (probe.is_object() && probe.contains("monitors") && probe["monitors"].is_array()) return probe["monitors"];
    return json::array();
}

bool object_has_exact_mode(const json& monitor, int64_t width, int64_t height, int64_t refresh_num, int64_t refresh_den) {
    if (!monitor.contains("modes") || !monitor["modes"].is_array()) return false;
    for (const auto& mode : monitor["modes"]) {
        if (!mode.is_object()) continue;
        const auto w = mode.find("width");
        const auto h = mode.find("height");
        const auto n = mode.find("refresh_num");
        const auto d = mode.find("refresh_den");
        if (w == mode.end() || h == mode.end() || n == mode.end() || d == mode.end()) continue;
        const auto iw = integer_value(*w);
        const auto ih = integer_value(*h);
        const auto in = integer_value(*n);
        const auto id = integer_value(*d);
        if (iw && ih && in && id && *iw == width && *ih == height && *in == refresh_num && *id == refresh_den) return true;
    }
    return false;
}

std::optional<json> get_monitor_mappings(const json& mappings, const std::string& monitor_id) {
    if (!mappings.is_object()) return std::nullopt;
    const auto version = mappings.find("schema_version");
    if (version == mappings.end() || integer_value(*version) != std::optional<int64_t>(1)) return std::nullopt;
    const auto monitors = mappings.find("monitors");
    if (monitors == mappings.end() || !monitors->is_object()) return std::nullopt;
    const auto mapping = monitors->find(monitor_id);
    if (mapping == monitors->end() || !mapping->is_object()) return std::nullopt;
    return *mapping;
}

const json* find_control_mapping(const json& monitor_mappings, const std::string& control) {
    if (!monitor_mappings.is_object()) return nullptr;
    const auto it = monitor_mappings.find(control);
    if (it == monitor_mappings.end() || !it->is_object()) return nullptr;
    return &(*it);
}

bool nvidia_status_ok(const json& nvidia) {
    if (!nvidia.is_object()) return false;
    const auto status = nvidia.find("status");
    if (status == nvidia.end() || !status->is_string()) return false;
    const std::string value = lower_ascii(status->get<std::string>());
    return value == "ok" || value == "ready" || value == "available" || value == "supported" || value == "success";
}

bool nvidia_combo_supported(const json& nvidia, const json& target) {
    if (!nvidia.is_object()) return false;
    const auto supported = nvidia.find("supported");
    if (supported == nvidia.end() || !supported->is_object()) return false;
    const auto combos = supported->find("combinations");
    if (combos == supported->end() || !combos->is_array()) return false;
    for (const auto& combo : *combos) {
        if (!combo.is_object()) continue;
        bool match = true;
        for (const char* key : { "bpc", "format", "range" }) {
            const auto a = combo.find(key);
            const auto b = target.find(key);
            if (a == combo.end() || b == target.end() || !equal_setting(*a, *b)) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool is_prevalidated_vcp_value(const json& mapping, uint32_t value) {
    const auto validated = mapping.find("validated_values");
    if (validated != mapping.end() && validated->is_array()) {
        for (const auto& item : *validated) {
            const auto parsed = uint32_value(item);
            if (parsed && *parsed == value) return true;
        }
    }

    // MCCS defines brightness (0x10) and contrast (0x12) as 0..100 controls.
    // Accept that numeric domain only when the capture explicitly recorded it.
    const auto code = mapping.contains("code") ? integer_value(mapping["code"]) : std::nullopt;
    const auto minimum = mapping.contains("minimum") ? uint32_value(mapping["minimum"]) : std::nullopt;
    const auto maximum = mapping.contains("maximum") ? uint32_value(mapping["maximum"]) : std::nullopt;
    return code && (*code == 0x10 || *code == 0x12) && minimum && maximum &&
           *minimum == 0 && *maximum == 100 && value <= 100;
}

std::string portuguese_message(std::string message) {
    static const std::vector<std::pair<std::string, std::string>> translations = {
        { "unknown settings group", "grupo de configuração desconhecido" },
        { "settings group must be an object or null", "o grupo deve ser um objeto ou null" },
        { "unknown display setting", "configuração de vídeo desconhecida" },
        { "a display mode requires width, height, refresh_num, and refresh_den together", "um modo de vídeo precisa informar resolução e frequência completos" },
        { "mode values must be positive integers", "os valores do modo precisam ser inteiros positivos" },
        { "requested mode is not present in the monitor's currently enumerated modes", "o modo solicitado não aparece entre os modos atualmente enumerados pelo monitor" },
        { "current display state is unavailable", "o estado atual de vídeo não está disponível" },
        { "current display mode is incomplete", "o modo de vídeo atual está incompleto" },
        { "HDR must be true, false, or null", "HDR precisa ser true, false ou null" },
        { "current HDR state is unavailable", "o estado atual de HDR não está disponível" },
        { "Windows reports no HDR support for this display", "o Windows informa que esta tela não oferece HDR" },
        { "current HDR state is unknown", "o estado atual de HDR é desconhecido" },
        { "a mode change while HDR is active requires a reversible HDR control", "não é seguro trocar o modo com HDR ativo sem controle reversível de HDR" },
        { "unknown NVIDIA display setting", "configuração NVIDIA desconhecida" },
        { "bpc must be a positive integer", "bpc precisa ser um inteiro positivo" },
        { "format and range must be non-empty strings", "formato e faixa precisam ser textos não vazios" },
        { "NVIDIA display control is not available", "o controle de saída NVIDIA não está disponível" },
        { "current value is unavailable", "o valor atual não está disponível" },
        { "requested bpc/format/range combination is not reported as supported", "a combinação bpc/formato/faixa solicitada não foi informada como compatível" },
        { "bpc, format, and range are all required to verify a complete output combination", "bpc, formato e faixa são necessários para verificar a combinação completa de saída" },
        { "NVIDIA output state is unavailable", "o estado da saída NVIDIA não está disponível" },
        { "schema v1 mapping for this exact monitor is missing or invalid", "o mapeamento schema v1 deste monitor está ausente ou inválido" },
        { "control mapping is missing", "o mapeamento deste controle está ausente" },
        { "mapping.validated must be true before this control can be applied", "mapping.validated precisa ser true antes de aplicar este controle" },
        { "VCP code must be in 1..255", "o código VCP precisa estar entre 1 e 255" },
        { "current VCP value is unreadable; refusing to apply without a rollback snapshot", "o valor VCP atual não pode ser lido; a aplicação foi bloqueada sem snapshot de reversão" },
        { "mapping must be an object", "o mapeamento precisa ser um objeto" },
        { "mapping values must be an object", "os valores do mapeamento precisam estar em um objeto" },
        { "enum value has no validated values map", "o valor enumerado não tem um mapa de valores" },
        { "requested enum value is absent from mapping", "o valor enumerado solicitado não existe no mapeamento" },
        { "mapped enum value must be an unsigned 32-bit integer", "o valor enumerado mapeado precisa ser um inteiro de 32 bits sem sinal" },
        { "VCP value must be an enum string or unsigned integer", "o valor VCP precisa ser um texto enumerado ou inteiro sem sinal" },
        { "numeric value is absent from mapping values", "o valor numérico não existe nos valores do mapeamento" },
        { "continuous mapping requires minimum and maximum", "um controle contínuo precisa informar mínimo e máximo" },
        { "requested value is outside the validated mapping range", "o valor solicitado está fora da faixa mapeada" },
        { "mapped value is below minimum", "o valor mapeado está abaixo do mínimo" },
        { "mapped value is above maximum", "o valor mapeado está acima do máximo" }
    };
    for (const auto& [source, translated] : translations) {
        if (message == source) return translated;
        if (message.size() > source.size() && message.rfind(source + ": ", 0) == 0) {
            return translated + ": " + message.substr(source.size() + 2);
        }
    }
    return message;
}

void add_error(json& errors, std::string path, std::string message) {
    errors.push_back({ { "path", std::move(path) }, { "message", portuguese_message(std::move(message)) } });
}

PreparedApply prepare_apply(const Profile& profile, const json& monitor, const json& mappings) {
    PreparedApply prepared;
    json errors = json::array();
    json warnings = json::array();
    prepared.report = { { "ok", false }, { "errors", errors }, { "warnings", warnings }, { "monitor_id", profile.monitor_id } };

    try {
        validate_profile(profile);
    } catch (const std::exception& ex) {
        add_error(errors, "profile", ex.what());
    }

    if (profile.monitor_id.empty()) add_error(errors, "profile.monitor_id", "a profile must be bound to a real monitor before applying");
    if (!monitor_id_matches(monitor, profile.monitor_id)) add_error(errors, "monitor.id", "the selected physical monitor identity does not match the profile binding");
    if (!profile.desired.is_object()) add_error(errors, "profile.desired", "desired settings must be an object");

    if (!errors.empty()) {
        prepared.report["errors"] = errors;
        return prepared;
    }

    static const std::set<std::string> top_keys = { "display", "nvidia", "monitor", "icc" };
    for (auto it = profile.desired.begin(); it != profile.desired.end(); ++it) {
        if (!top_keys.contains(it.key())) add_error(errors, "profile.desired." + it.key(), "unknown settings group");
        if (it.key() == "icc") {
            if (!it.value().is_null()) add_error(errors, "profile.desired.icc", "aplicação de perfil ICC ainda não é suportada; use null para preservar o perfil atual");
            continue;
        }
        if (!it.value().is_null() && !it.value().is_object()) add_error(errors, "profile.desired." + it.key(), "settings group must be an object or null");
    }

    bool requested_mode_is_enumerated = true;
    if (profile.desired.contains("display") && profile.desired["display"].is_object()) {
        const json& requested = profile.desired["display"];
        const auto current_it = monitor.find("display");
        const json* current = current_it != monitor.end() && current_it->is_object() ? &(*current_it) : nullptr;
        static const std::set<std::string> display_keys = { "width", "height", "refresh_num", "refresh_den", "hdr" };
        for (auto it = requested.begin(); it != requested.end(); ++it) {
            if (!display_keys.contains(it.key())) add_error(errors, "profile.desired.display." + it.key(), "unknown display setting");
        }

        bool any_mode_field = false;
        bool all_mode_fields = true;
        for (const char* key : { "width", "height", "refresh_num", "refresh_den" }) {
            const auto it = requested.find(key);
            if (it != requested.end() && !it->is_null()) any_mode_field = true;
            if (it == requested.end() || it->is_null()) all_mode_fields = false;
        }
        if (any_mode_field && !all_mode_fields) {
            add_error(errors, "profile.desired.display", "a display mode requires width, height, refresh_num, and refresh_den together");
        } else if (any_mode_field && all_mode_fields) {
            prepared.mode_requested = true;
            int64_t values[4] = {};
            const char* keys[4] = { "width", "height", "refresh_num", "refresh_den" };
            bool valid_values = true;
            for (int i = 0; i < 4; ++i) {
                const auto parsed = integer_value(requested[keys[i]]);
                if (!parsed || *parsed <= 0) {
                    add_error(errors, std::string("profile.desired.display.") + keys[i], "mode values must be positive integers");
                    valid_values = false;
                } else {
                    values[i] = *parsed;
                    prepared.display_mode[keys[i]] = *parsed;
                }
            }
            if (valid_values && !object_has_exact_mode(monitor, values[0], values[1], values[2], values[3])) {
                requested_mode_is_enumerated = false;
            }
            if (valid_values) {
                if (!current) {
                    add_error(errors, "monitor.display", "current display state is unavailable");
                } else {
                    const char* current_keys[4] = { "width", "height", "refresh_num", "refresh_den" };
                    bool current_valid = true;
                    for (int i = 0; i < 4; ++i) {
                        const auto field = current->find(current_keys[i]);
                        if (field == current->end() || !integer_value(*field)) current_valid = false;
                    }
                    if (!current_valid) {
                        add_error(errors, "monitor.display", "current display mode is incomplete");
                    } else {
                        prepared.mode_changed = !equal_setting((*current)["width"], requested["width"]) ||
                                                !equal_setting((*current)["height"], requested["height"]) ||
                                                !equal_setting((*current)["refresh_num"], requested["refresh_num"]) ||
                                                !equal_setting((*current)["refresh_den"], requested["refresh_den"]);
                    }
                }
            }
        }

        const auto hdr = requested.find("hdr");
        if (hdr != requested.end() && !hdr->is_null()) {
            prepared.hdr_requested = true;
            const auto target = bool_value(*hdr);
            if (!target) {
                add_error(errors, "profile.desired.display.hdr", "HDR must be true, false, or null");
            } else {
                prepared.hdr_target = *target;
                if (!current) {
                    add_error(errors, "monitor.display", "current HDR state is unavailable");
                } else {
                    const auto supported = current->find("hdr_supported");
                    const auto is_supported = supported == current->end() ? std::nullopt : bool_value(*supported);
                    const auto current_hdr = current->find("hdr");
                    const auto current_value = current_hdr == current->end() ? std::nullopt : bool_value(*current_hdr);
                    if (!is_supported || !*is_supported) add_error(errors, "monitor.display.hdr_supported", "Windows reports no HDR support for this display");
                    if (!current_value) add_error(errors, "monitor.display.hdr", "current HDR state is unknown");
                    else {
                        prepared.hdr_current = *current_value;
                        prepared.hdr_known = true;
                    }
                }
            }
        } else if (current) {
            const auto current_hdr = current->find("hdr");
            const auto current_value = current_hdr == current->end() ? std::nullopt : bool_value(*current_hdr);
            if (current_value) {
                prepared.hdr_current = *current_value;
                prepared.hdr_known = true;
            }
        }

        if (prepared.mode_changed && prepared.hdr_known && prepared.hdr_current) {
            if (!current || !current->contains("hdr_supported") || !bool_value((*current)["hdr_supported"]).value_or(false)) {
                add_error(errors, "monitor.display.hdr_supported", "a mode change while HDR is active requires a reversible HDR control");
            }
        }
    }

    if (profile.desired.contains("nvidia") && profile.desired["nvidia"].is_object()) {
        const json& requested = profile.desired["nvidia"];
        const auto current_it = monitor.find("nvidia");
        const json* current = current_it != monitor.end() && current_it->is_object() ? &(*current_it) : nullptr;
        static const std::set<std::string> nvidia_keys = { "bpc", "format", "range" };
        for (auto it = requested.begin(); it != requested.end(); ++it) {
            if (!nvidia_keys.contains(it.key())) add_error(errors, "profile.desired.nvidia." + it.key(), "unknown NVIDIA display setting");
        }
        json target = json::object();
        bool any_value = false;
        if (current) {
            for (const char* key : { "bpc", "format", "range" }) {
                const auto old_value = current->find(key);
                if (old_value != current->end() && !old_value->is_null()) target[key] = *old_value;
            }
        }
        for (const char* key : { "bpc", "format", "range" }) {
            const auto value = requested.find(key);
            if (value == requested.end() || value->is_null()) continue;
            any_value = true;
            if (std::string(key) == "bpc") {
                const auto parsed = integer_value(*value);
                if (!parsed || *parsed <= 0 || *parsed > 64) add_error(errors, std::string("profile.desired.nvidia.") + key, "bpc must be a positive integer");
                else target[key] = *parsed;
            } else if (!value->is_string() || value->get<std::string>().empty()) {
                add_error(errors, std::string("profile.desired.nvidia.") + key, "format and range must be non-empty strings");
            } else {
                target[key] = *value;
            }
        }
        if (any_value && current) {
            if (!nvidia_status_ok(*current)) add_error(errors, "monitor.nvidia.status", "NVIDIA display control is not available");
            for (const char* key : { "bpc", "format", "range" }) {
                const auto old_value = current->find(key);
                const auto target_value = target.find(key);
                if (target_value != target.end() && old_value == current->end()) add_error(errors, std::string("monitor.nvidia.") + key, "current value is unavailable");
            }
            if (target.size() == 3 && nvidia_status_ok(*current)) {
                const bool differs = !equal_setting((*current)["bpc"], target["bpc"]) ||
                                     !equal_setting((*current)["format"], target["format"]) ||
                                     !equal_setting((*current)["range"], target["range"]);
                if (differs && !nvidia_combo_supported(*current, target)) {
                    add_error(errors, "profile.desired.nvidia", "requested bpc/format/range combination is not reported as supported");
                } else if (differs) {
                    prepared.nvidia = target;
                }
            } else if (target.size() != 3) {
                add_error(errors, "profile.desired.nvidia", "bpc, format, and range are all required to verify a complete output combination");
            }
        } else if (any_value) {
            add_error(errors, "monitor.nvidia", "NVIDIA output state is unavailable");
        }
    }

    const json* requested_monitor = nullptr;
    if (profile.desired.contains("monitor") && profile.desired["monitor"].is_object()) requested_monitor = &profile.desired["monitor"];
    std::optional<json> monitor_mappings;
    if (requested_monitor) monitor_mappings = get_monitor_mappings(mappings, profile.monitor_id);
    if (requested_monitor) {
        if (!monitor_mappings) {
            for (auto it = requested_monitor->begin(); it != requested_monitor->end(); ++it) {
                if (!it.value().is_null()) add_error(errors, "mappings.monitors." + profile.monitor_id, "schema v1 mapping for this exact monitor is missing or invalid");
            }
        } else {
            for (auto it = requested_monitor->begin(); it != requested_monitor->end(); ++it) {
                if (it.value().is_null()) continue;
                std::string blocked_reason;
                if (is_blocked_control(it.key(), it.value(), blocked_reason)) {
                    add_error(errors, "profile.desired.monitor." + it.key(), blocked_reason);
                    continue;
                }
                const json* mapping = find_control_mapping(*monitor_mappings, it.key());
                if (!mapping) {
                    add_error(errors, "mappings.monitors." + profile.monitor_id + "." + it.key(), "control mapping is missing");
                    continue;
                }
                const auto validated = mapping->find("validated");
                if (validated == mapping->end() || !validated->is_boolean() || !validated->get<bool>()) {
                    add_error(errors, "mappings.monitors." + profile.monitor_id + "." + it.key(), "mapping.validated must be true before this control can be applied");
                    continue;
                }
                const auto code_it = mapping->find("code");
                const auto code = code_it == mapping->end() ? std::nullopt : integer_value(*code_it);
                if (!code || *code < 1 || *code > 255) {
                    add_error(errors, "mappings.monitors." + profile.monitor_id + "." + it.key() + ".code", "VCP code must be in 1..255");
                    continue;
                }
                std::string blocked_code_reason;
                if (is_blocked_vcp_code(static_cast<int>(*code), blocked_code_reason)) {
                    add_error(errors, "mappings.monitors." + profile.monitor_id + "." + it.key() + ".code", blocked_code_reason);
                    continue;
                }
                std::string value_error;
                const auto desired_value = mapped_vcp_value(*mapping, it.value(), value_error);
                if (!desired_value) {
                    add_error(errors, "profile.desired.monitor." + it.key(), value_error);
                    continue;
                }
                if (!is_prevalidated_vcp_value(*mapping, *desired_value)) {
                    add_error(errors, "profile.desired.monitor." + it.key(), "valor ainda não foi validado por teste físico guiado");
                    continue;
                }
                const auto current_value = read_vcp_current(monitor, static_cast<int>(*code));
                if (!current_value) {
                    add_error(errors, "monitor.vcp." + hex_code(static_cast<int>(*code)), "current VCP value is unreadable; refusing to apply without a rollback snapshot");
                    continue;
                }
                if (*current_value != *desired_value) {
                    prepared.vcp.push_back({ it.key(), static_cast<int>(*code), *desired_value, *current_value,
                                             normalized_name(it.key()) == "dual_mode" });
                }
            }
        }
    }

    if (prepared.mode_requested && !requested_mode_is_enumerated) {
        const bool can_expose_after_dual_mode = std::any_of(prepared.vcp.begin(), prepared.vcp.end(), [](const VcpChange& change) {
            return change.dual_mode;
        });
        if (can_expose_after_dual_mode) {
            prepared.mode_requires_revalidation = true;
            warnings.push_back({ { "path", "profile.desired.display" },
                                 { "message", "o modo será validado novamente depois da alteração dual_mode; nenhuma resolução será inferida" } });
        } else {
            add_error(errors, "profile.desired.display", "requested mode is not present in the monitor's currently enumerated modes");
        }
    }

    prepared.valid = errors.empty();
    prepared.report["ok"] = prepared.valid;
    prepared.report["errors"] = errors;
    prepared.report["warnings"] = warnings;
    prepared.report["plan"] = {
        { "display", prepared.display_mode },
        { "mode_requires_revalidation_after_dual_mode", prepared.mode_requires_revalidation },
        { "nvidia", prepared.nvidia },
        { "monitor_vcp_changes", json::array() }
    };
    for (const auto& change : prepared.vcp) {
        prepared.report["plan"]["monitor_vcp_changes"].push_back({
            { "control", change.name }, { "code", change.code }, { "before", change.current }, { "after", change.desired }
        });
    }
    return prepared;
}

std::vector<int> validated_requested_codes(const Profile& profile, const json& mappings) {
    std::vector<int> codes;
    if (!profile.desired.is_object() || !profile.desired.contains("monitor") || !profile.desired["monitor"].is_object()) return codes;
    const auto per_monitor = get_monitor_mappings(mappings, profile.monitor_id);
    if (!per_monitor) return codes;
    for (auto it = profile.desired["monitor"].begin(); it != profile.desired["monitor"].end(); ++it) {
        if (it.value().is_null()) continue;
        const json* mapping = find_control_mapping(*per_monitor, it.key());
        if (!mapping) continue;
        const auto valid = mapping->find("validated");
        const auto code_it = mapping->find("code");
        if (valid == mapping->end() || !valid->is_boolean() || !valid->get<bool>() || code_it == mapping->end()) continue;
        const auto code = integer_value(*code_it);
        if (code && *code >= 1 && *code <= 255) codes.push_back(static_cast<int>(*code));
    }
    std::sort(codes.begin(), codes.end());
    codes.erase(std::unique(codes.begin(), codes.end()), codes.end());
    return codes;
}

std::optional<json> resolved_mapping_bindings(const Profile& profile, const json& mappings) {
    json bindings = json::object();
    if (!profile.desired.is_object() || !profile.desired.contains("monitor") || profile.desired["monitor"].is_null()) {
        return bindings;
    }
    if (!profile.desired["monitor"].is_object()) return std::nullopt;
    const auto per_monitor = get_monitor_mappings(mappings, profile.monitor_id);
    for (auto it = profile.desired["monitor"].begin(); it != profile.desired["monitor"].end(); ++it) {
        if (it.value().is_null()) continue;
        if (!per_monitor) return std::nullopt;
        const json* mapping = find_control_mapping(*per_monitor, it.key());
        if (!mapping) return std::nullopt;
        const auto validated = mapping->find("validated");
        if (validated == mapping->end() || !validated->is_boolean() || !validated->get<bool>()) return std::nullopt;
        const auto code_it = mapping->find("code");
        const auto code = code_it == mapping->end() ? std::nullopt : integer_value(*code_it);
        if (!code || *code < 1 || *code > 255) return std::nullopt;
        std::string error;
        const auto value = mapped_vcp_value(*mapping, it.value(), error);
        if (!value) return std::nullopt;
        bindings[it.key()] = { { "code", *code }, { "value", *value } };
    }
    return bindings;
}

json load_json_or(const fs::path& path, const json& fallback) {
    try {
        if (!fs::exists(path)) return fallback;
        return read_json(path);
    } catch (...) {
        return fallback;
    }
}

fs::path journal_file(const fs::path& root) { return root / L"apply_journal.json"; }

bool is_active_status(const std::string& status) {
    return status == "applying" || status == "pending" || status == "rolling_back" || status == "rollback_failed";
}

bool transaction_is_validated(const fs::path& root, const Profile& profile, const std::string& monitor_id,
                              const json& mappings) {
    const auto expected_bindings = resolved_mapping_bindings(profile, mappings);
    if (!expected_bindings) return false;
    const json file = load_json_or(root / L"validations.json", json::object());
    if (!file.is_object() || !file.contains("schema_version") || integer_value(file["schema_version"]) != std::optional<int64_t>(1) ||
        !file.contains("combinations") || !file["combinations"].is_array()) return false;
    for (const auto& combo : file["combinations"]) {
        if (!combo.is_object() || !combo.value("validated", false)) continue;
        if (combo.value("monitor_id", std::string()) == monitor_id && combo.value("profile_id", std::string()) == profile.id &&
            combo.contains("desired") && combo["desired"] == profile.desired &&
            combo.contains("mapping_bindings") && combo["mapping_bindings"] == *expected_bindings) return true;
    }
    return false;
}

bool automation_enabled(const fs::path& root) {
    const json config = load_json_or(root / L"config.json", json::object());
    if (!config.is_object()) return false;
    const auto enabled = config.find("automation");
    return enabled != config.end() && enabled->is_boolean() && enabled->get<bool>();
}

void persist_validation(const fs::path& root, const Profile& profile, const std::string& monitor_id,
                        const json& mapping_bindings) {
    json validations = load_json_or(root / L"validations.json", json::object());
    if (!validations.is_object()) validations = json::object();
    validations["schema_version"] = 1;
    if (!validations.contains("combinations") || !validations["combinations"].is_array()) validations["combinations"] = json::array();
    json kept = json::array();
    for (const auto& combo : validations["combinations"]) {
        if (combo.is_object() && combo.value("monitor_id", std::string()) == monitor_id && combo.value("profile_id", std::string()) == profile.id) continue;
        kept.push_back(combo);
    }
    kept.push_back({
        { "monitor_id", monitor_id }, { "profile_id", profile.id }, { "desired", profile.desired },
        { "mapping_bindings", mapping_bindings }, { "validated", true }, { "validated_at", utc_now() }
    });
    validations["combinations"] = std::move(kept);
    atomic_json(root / L"validations.json", validations);
}

bool persist_guided_mapping_validation(const fs::path& root, const std::string& monitor_id,
                                       const json& guided_control, std::string& error) {
    if (!guided_control.is_object() || !guided_control.contains("control_name") ||
        !guided_control["control_name"].is_string() || !guided_control.contains("mapping") ||
        !guided_control["mapping"].is_object()) {
        error = "o diário de teste guiado não contém um mapeamento íntegro";
        return false;
    }
    const std::string control_name = guided_control["control_name"].get<std::string>();
    const json expected_mapping = guided_control["mapping"];
    const MappingEvidence evidence = validate_mapping_evidence(control_name, expected_mapping);
    if (!evidence.valid) {
        error = evidence.error;
        return false;
    }
    json mappings = load_json_or(root / L"mappings.json", json::object());
    const auto per_monitor = get_monitor_mappings(mappings, monitor_id);
    const json* saved = per_monitor ? find_control_mapping(*per_monitor, control_name) : nullptr;
    if (!saved || *saved != expected_mapping) {
        error = "o mapeamento salvo mudou durante o teste; ele continuará sem validação";
        return false;
    }

    json validated_values = json::array();
    std::set<uint32_t> unique;
    const auto previous = saved->find("validated_values");
    if (previous != saved->end() && previous->is_array()) {
        for (const auto& item : *previous) {
            const auto value = uint32_value(item);
            if (value) unique.insert(*value);
        }
    }
    for (uint32_t value : evidence.values) unique.insert(value);
    for (uint32_t value : unique) validated_values.push_back(value);

    mappings["monitors"][monitor_id][control_name]["validated_values"] = std::move(validated_values);
    mappings["monitors"][monitor_id][control_name]["validated"] = true;
    try {
        atomic_json(root / L"mappings.json", mappings);
    } catch (const std::exception& ex) {
        error = std::string("não foi possível salvar a validação do mapeamento: ") + ex.what();
        return false;
    }
    return true;
}

bool current_process_identity(DWORD pid, uint64_t expected_creation) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!process) {
        const DWORD error = GetLastError();
        // A nonexistent PID is known-dead. For access or query failures, fail
        // closed and let recovery wait rather than risk writing during an
        // unverified foreign owner's operation.
        return error != ERROR_INVALID_PARAMETER;
    }
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool got_times = GetProcessTimes(process, &created, &exited, &kernel, &user) != FALSE;
    const ULONGLONG creation = (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    const DWORD wait = WaitForSingleObject(process, 0);
    CloseHandle(process);
    if (wait == WAIT_OBJECT_0) return false;
    if (!got_times || wait == WAIT_FAILED) return true;
    return expected_creation == 0 || creation == expected_creation;
}

uint64_t process_creation_time(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool ok = GetProcessTimes(process, &created, &exited, &kernel, &user) != FALSE;
    CloseHandle(process);
    if (!ok) return 0;
    return (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

bool launch_watchdog(const fs::path& journal, DWORD owner_pid, const std::string& transaction_id) {
#ifdef WING_ENGINE_TESTS
    (void)journal;
    (void)owner_pid;
    (void)transaction_id;
    return true;
#else
    wchar_t exe[MAX_PATH + 1] = {};
    const DWORD size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (size == 0 || size >= MAX_PATH) return false;
    std::wstring command = L"\"" + std::wstring(exe, size) + L"\" --watchdog \"" + journal.wstring() +
                           L"\" --owner " + std::to_wstring(owner_pid) + L" --transaction \"" + widen(transaction_id) + L"\"";
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(exe, buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    if (!created) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
#endif
}

json make_rollback_snapshot(const json& monitor, const PreparedApply& prepared) {
    json snapshot = { { "monitor_id", monitor.value("id", std::string()) }, { "display", json::object() },
                      { "nvidia", json::object() }, { "vcp", json::object() } };
    if (prepared.mode_changed) {
        const json& display = monitor["display"];
        for (const char* key : { "width", "height", "refresh_num", "refresh_den" }) {
            if (display.contains(key) && !display[key].is_null()) snapshot["display"][key] = display[key];
        }
    }
    if (prepared.hdr_requested || (prepared.mode_changed && prepared.hdr_known && prepared.hdr_current)) {
        if (prepared.hdr_known) snapshot["display"]["hdr"] = prepared.hdr_current;
    }
    if (!prepared.nvidia.empty()) {
        const json& nvidia = monitor["nvidia"];
        for (const char* key : { "bpc", "format", "range" }) {
            if (nvidia.contains(key) && !nvidia[key].is_null()) snapshot["nvidia"][key] = nvidia[key];
        }
    }
    for (const auto& change : prepared.vcp) {
        snapshot["vcp"][change.name] = { { "code", change.code }, { "value", change.current } };
    }
    return snapshot;
}

json make_diff_report(const json& before, const json& after) {
    return diff_snapshots(before, after);
}

Outcome do_restore(Hardware& hardware, const fs::path& root, const json& snapshot) {
    if (!snapshot.is_object() || !snapshot.contains("monitor_id") || !snapshot["monitor_id"].is_string() || snapshot["monitor_id"].get<std::string>().empty()) {
        return { false, "O snapshot de reversão não contém a identidade exata do monitor.", json::object() };
    }
    const std::string monitor_id = snapshot["monitor_id"].get<std::string>();
    json mappings = load_json_or(root / L"mappings.json", json::object());
    auto found_monitor = [&]() -> json {
        try {
            const json probed = monitors_from_probe(hardware.probe());
            for (const auto& candidate : probed) if (monitor_id_matches(candidate, monitor_id)) return candidate;
        } catch (...) {
            return json::object();
        }
        return json::object();
    };
    json current = found_monitor();
    if (!monitor_id_matches(current, monitor_id)) return { false, "O monitor vinculado ao snapshot de reversão não está conectado com a identidade salva.", json::object() };

    json errors = json::array();
    json restored = json::array();
    auto capture = [&](const std::string& phase, const Outcome& result) {
        if (result.ok) restored.push_back(phase);
        else errors.push_back({ { "phase", phase }, { "message", result.message } });
    };

    const json display_snapshot = snapshot.value("display", json::object());
    const bool has_mode = display_snapshot.is_object() &&
        display_snapshot.contains("width") && display_snapshot.contains("height") &&
        display_snapshot.contains("refresh_num") && display_snapshot.contains("refresh_den");
    const bool has_hdr = display_snapshot.is_object() && display_snapshot.contains("hdr") && display_snapshot["hdr"].is_boolean();

    // Restore dual mode first so the saved physical mode can be exposed again.
    const json vcp_snapshot = snapshot.value("vcp", json::object());
    auto restore_vcp_control = [&](const std::string& name, const json& saved, bool require_dual) {
        if (!saved.is_object()) return;
        const std::string normalized = normalized_name(name);
        if ((normalized == "dual_mode") != require_dual) return;
        const auto code_it = saved.find("code");
        const auto value_it = saved.find("value");
        const auto code_value = code_it == saved.end() ? std::nullopt : integer_value(*code_it);
        const auto old_value = value_it == saved.end() ? std::nullopt : uint32_value(*value_it);
        if (!code_value || *code_value < 1 || *code_value > 255 || !old_value) {
            errors.push_back({ { "phase", "vcp:" + name }, { "message", "invalid rollback VCP snapshot" } });
            return;
        }
        const auto per_monitor = get_monitor_mappings(mappings, monitor_id);
        const json* mapping = per_monitor ? find_control_mapping(*per_monitor, name) : nullptr;
        const bool permanently_validated = mapping && mapping->contains("validated") && (*mapping)["validated"].is_boolean() && (*mapping)["validated"].get<bool>();
        const bool guided_test = saved.value("guided_test", false) && mapping && validate_mapping_evidence(name, *mapping).valid;
        if (!mapping || (!permanently_validated && !guided_test) || mapping->value("code", -1) != *code_value) {
            errors.push_back({ { "phase", "vcp:" + name }, { "message", "rollback mapping is absent, unvalidated, or no longer matches the saved code" } });
            return;
        }
        std::string range_error;
        const auto old_in_mapping = mapped_vcp_value(*mapping, *old_value, range_error);
        if (!old_in_mapping || *old_in_mapping != *old_value) {
            errors.push_back({ { "phase", "vcp:" + name }, { "message", "saved rollback value is outside the validated mapping" } });
            return;
        }
        try {
            current = hardware.read(monitor_id, { static_cast<int>(*code_value) });
        } catch (const std::exception& ex) {
            errors.push_back({ { "phase", "vcp:" + name }, { "message", std::string("falha ao ler o controle VCP antes da reversão: ") + ex.what() } });
            return;
        }
        if (!monitor_id_matches(current, monitor_id)) {
            errors.push_back({ { "phase", "vcp:" + name }, { "message", "a leitura do controle VCP não retornou a identidade exata do monitor" } });
            return;
        }
        const auto now = read_vcp_current(current, static_cast<int>(*code_value));
        if (now && *now == *old_value) {
            restored.push_back("vcp:" + name + ":already-restored");
            return;
        }
        const Outcome result = hardware.set_vcp(monitor_id, static_cast<int>(*code_value), *old_value);
        capture("vcp:" + name, result);
    };

    if (vcp_snapshot.is_object()) {
        for (auto it = vcp_snapshot.begin(); it != vcp_snapshot.end(); ++it) restore_vcp_control(it.key(), it.value(), true);
    }

    current = found_monitor();
    bool mode_needs_restore = false;
    if (has_mode && monitor_id_matches(current, monitor_id) && current.contains("display") && current["display"].is_object()) {
        const json now = current["display"];
        mode_needs_restore = false;
        for (const char* key : { "width", "height", "refresh_num", "refresh_den" }) {
            if (!now.contains(key) || !display_snapshot.contains(key) || !equal_setting(now[key], display_snapshot[key])) {
                mode_needs_restore = true;
            }
        }
    }
    if (has_hdr && has_mode && mode_needs_restore && current.contains("display") && current["display"].is_object() &&
        current["display"].value("hdr", false) && current["display"].value("hdr_supported", false)) {
        const Outcome off = hardware.set_hdr(monitor_id, false);
        capture("hdr-temporary-off", off);
    }

    if (has_mode) {
        current = found_monitor();
        if (!monitor_id_matches(current, monitor_id)) {
            errors.push_back({ { "phase", "display-mode" }, { "message", "exact rollback monitor identity disappeared before mode restore" } });
        } else {
            json now = current.value("display", json::object());
            bool same = now.is_object();
            for (const char* key : { "width", "height", "refresh_num", "refresh_den" }) {
                if (!now.contains(key) || !display_snapshot.contains(key) || !equal_setting(now[key], display_snapshot[key])) same = false;
            }
            if (same) restored.push_back("display-mode:already-restored");
            else capture("display-mode", hardware.set_display(monitor_id, display_snapshot));
        }
    }

    const json nvidia_snapshot = snapshot.value("nvidia", json::object());
    if (nvidia_snapshot.is_object() && !nvidia_snapshot.empty()) {
        current = found_monitor();
        if (!monitor_id_matches(current, monitor_id)) {
            errors.push_back({ { "phase", "nvidia" }, { "message", "exact rollback monitor identity disappeared before NVIDIA restore" } });
        } else {
            json now = current.value("nvidia", json::object());
            bool same = true;
            for (auto it = nvidia_snapshot.begin(); it != nvidia_snapshot.end(); ++it) {
                if (!now.contains(it.key()) || !equal_setting(now[it.key()], it.value())) same = false;
            }
            if (same) restored.push_back("nvidia:already-restored");
            else capture("nvidia", hardware.set_nvidia(monitor_id, nvidia_snapshot));
        }
    }

    if (vcp_snapshot.is_object()) {
        for (auto it = vcp_snapshot.begin(); it != vcp_snapshot.end(); ++it) restore_vcp_control(it.key(), it.value(), false);
    }

    if (has_hdr) {
        current = found_monitor();
        if (!monitor_id_matches(current, monitor_id)) {
            errors.push_back({ { "phase", "hdr" }, { "message", "exact rollback monitor identity disappeared before HDR restore" } });
        } else {
            const json now = current.value("display", json::object());
            const auto current_hdr = now.find("hdr");
            if (current_hdr != now.end() && current_hdr->is_boolean() && current_hdr->get<bool>() == display_snapshot["hdr"].get<bool>()) {
                restored.push_back("hdr:already-restored");
            } else {
                const Outcome result = hardware.set_hdr(monitor_id, display_snapshot["hdr"].get<bool>());
                capture("hdr", result);
            }
        }
    }

    std::vector<int> vcp_codes;
    if (vcp_snapshot.is_object()) {
        for (auto it = vcp_snapshot.begin(); it != vcp_snapshot.end(); ++it) {
            if (!it.value().is_object() || !it.value().contains("code")) continue;
            const auto code = integer_value(it.value()["code"]);
            if (code && *code >= 1 && *code <= 255) vcp_codes.push_back(static_cast<int>(*code));
        }
    }
    std::sort(vcp_codes.begin(), vcp_codes.end());
    vcp_codes.erase(std::unique(vcp_codes.begin(), vcp_codes.end()), vcp_codes.end());
    try {
        const json verified = hardware.read(monitor_id, vcp_codes);
        if (!monitor_id_matches(verified, monitor_id)) {
            errors.push_back({ { "phase", "readback" }, { "message", "a leitura final não retornou a identidade exata do monitor" } });
        } else {
            const json actual_display = verified.value("display", json::object());
            for (auto it = display_snapshot.begin(); display_snapshot.is_object() && it != display_snapshot.end(); ++it) {
                if (!actual_display.contains(it.key()) || !equal_setting(actual_display[it.key()], it.value())) {
                    errors.push_back({ { "phase", "readback:display:" + it.key() }, { "message", "o valor restaurado não corresponde ao estado salvo" } });
                }
            }
            const json actual_nvidia = verified.value("nvidia", json::object());
            for (auto it = nvidia_snapshot.begin(); nvidia_snapshot.is_object() && it != nvidia_snapshot.end(); ++it) {
                if (!actual_nvidia.contains(it.key()) || !equal_setting(actual_nvidia[it.key()], it.value())) {
                    errors.push_back({ { "phase", "readback:nvidia:" + it.key() }, { "message", "o valor restaurado não corresponde ao estado salvo" } });
                }
            }
            for (auto it = vcp_snapshot.begin(); vcp_snapshot.is_object() && it != vcp_snapshot.end(); ++it) {
                if (!it.value().is_object() || !it.value().contains("code") || !it.value().contains("value")) continue;
                const auto code = integer_value(it.value()["code"]);
                const auto value = uint32_value(it.value()["value"]);
                if (!code || !value || *code < 1 || *code > 255) continue;
                const auto actual = read_vcp_current(verified, static_cast<int>(*code));
                if (!actual || *actual != *value) {
                    errors.push_back({ { "phase", "readback:vcp:" + it.key() }, { "message", "o valor restaurado não corresponde ao estado salvo" } });
                }
            }
        }
    } catch (const std::exception& ex) {
        errors.push_back({ { "phase", "readback" }, { "message", std::string("falha na leitura de confirmação: ") + ex.what() } });
    }

    json observed = { { "restored", restored }, { "errors", errors } };
    if (!errors.empty()) return { false, "A reversão não confirmou todos os valores salvos.", observed };
    return { true, "O estado anterior foi restaurado e confirmado por leitura.", observed };
}

Outcome safe_do_restore(Hardware& hardware, const fs::path& root, const json& snapshot) {
    try {
        return do_restore(hardware, root, snapshot);
    } catch (const std::exception& ex) {
        return { false, std::string("A restauração lançou uma exceção: ") + ex.what(), json::object() };
    } catch (...) {
        return { false, "A restauração lançou uma exceção desconhecida.", json::object() };
    }
}

std::optional<DWORD> journal_owner(const json& journal) {
    if (!journal.is_object() || !journal.contains("owner_pid")) return std::nullopt;
    const auto pid = integer_value(journal["owner_pid"]);
    if (!pid || *pid <= 0 || *pid > std::numeric_limits<DWORD>::max()) return std::nullopt;
    return static_cast<DWORD>(*pid);
}

bool journal_owner_alive(const json& journal, DWORD requested_pid) {
    const auto owner = journal_owner(journal);
    if (!owner || *owner != requested_pid) return false;
    const auto creation = journal.find("owner_creation");
    const uint64_t expected = creation != journal.end() ? (uint64_t_value(*creation).value_or(0)) : 0;
    return current_process_identity(*owner, expected);
}

} // namespace

json diff_snapshots(const json& before, const json& after) {
    json diff = { { "display", json::object() }, { "nvidia", json::object() }, { "vcp", json::object() } };
    auto compare_group = [&](const char* group, std::initializer_list<const char*> fields) {
        const json old_group = before.is_object() ? before.value(group, json::object()) : json::object();
        const json new_group = after.is_object() ? after.value(group, json::object()) : json::object();
        for (const char* field : fields) {
            const bool old_has = old_group.is_object() && old_group.contains(field) && !old_group[field].is_null();
            const bool new_has = new_group.is_object() && new_group.contains(field) && !new_group[field].is_null();
            if (old_has == new_has && (!old_has || equal_setting(old_group[field], new_group[field]))) continue;
            diff[group][field] = { { "before", old_has ? old_group[field] : json(nullptr) }, { "after", new_has ? new_group[field] : json(nullptr) } };
        }
    };
    compare_group("display", { "width", "height", "refresh_num", "refresh_den", "hdr" });
    compare_group("nvidia", { "bpc", "format", "range" });

    const json old_vcp = before.is_object() ? before.value("vcp", json::object()) : json::object();
    const json new_vcp = after.is_object() ? after.value("vcp", json::object()) : json::object();
    std::set<std::string> codes;
    if (old_vcp.is_object()) for (auto it = old_vcp.begin(); it != old_vcp.end(); ++it) codes.insert(it.key());
    if (new_vcp.is_object()) for (auto it = new_vcp.begin(); it != new_vcp.end(); ++it) codes.insert(it.key());
    auto vcp_current = [](const json& group, const std::string& key) -> std::optional<json> {
        if (!group.is_object() || !group.contains(key) || !group[key].is_object() || !group[key].contains("current") || group[key]["current"].is_null()) return std::nullopt;
        return group[key]["current"];
    };
    for (const auto& code : codes) {
        const auto old_value = vcp_current(old_vcp, code);
        const auto new_value = vcp_current(new_vcp, code);
        if (old_value.has_value() == new_value.has_value() && (!old_value || equal_setting(*old_value, *new_value))) continue;
        diff["vcp"][code] = { { "before", old_value ? *old_value : json(nullptr) }, { "after", new_value ? *new_value : json(nullptr) } };
    }
    return diff;
}

ApplyEngine::ApplyEngine(Hardware& hardware, fs::path root) : hardware_(hardware), root_(std::move(root)) {}

json ApplyEngine::preflight(const Profile& profile, const json& monitor, const json& mappings) const {
    try {
        return prepare_apply(profile, monitor, mappings).report;
    } catch (const std::exception& ex) {
        return { { "ok", false }, { "errors", json::array({ { { "path", "preflight" }, { "message", ex.what() } } }) }, { "warnings", json::array() } };
    }
}

json ApplyEngine::capture_snapshot(const std::string& monitor_id) {
    json result = { { "schema_version", 1 }, { "ok", false }, { "complete", false }, { "monitor_id", monitor_id },
                    { "display", json::object() }, { "nvidia", json::object() }, { "vcp", json::object() }, { "omitted", json::array() } };
    if (monitor_id.empty()) {
        result["error"] = "O perfil precisa estar vinculado a um monitor físico.";
        return result;
    }
    MutexGuard lock;
    if (!lock.handle || !lock.acquired || lock.abandoned) {
        result["error"] = "Não foi possível obter o bloqueio do motor para capturar o estado.";
        return result;
    }
    const json journal = load_json_or(journal_file(root_), json::object());
    if (journal.is_object() && is_active_status(journal.value("status", std::string()))) {
        result["error"] = "Há uma transação de monitor pendente; conclua ou reverta antes de capturar o estado.";
        return result;
    }

    json monitors;
    try { monitors = monitors_from_probe(hardware_.probe()); }
    catch (const std::exception& ex) {
        result["error"] = std::string("Falha ao detectar o monitor: ") + ex.what();
        return result;
    }
    json target = json::object();
    for (const auto& candidate : monitors) {
        if (monitor_id_matches(candidate, monitor_id)) { target = candidate; break; }
    }
    if (!monitor_id_matches(target, monitor_id)) {
        result["error"] = "O monitor vinculado não está conectado; nenhum monitor alternativo foi escolhido.";
        return result;
    }

    const json mappings = load_json_or(root_ / L"mappings.json", json::object());
    std::vector<int> codes;
    const auto per_monitor = get_monitor_mappings(mappings, monitor_id);
    if (per_monitor) {
        for (auto it = per_monitor->begin(); it != per_monitor->end(); ++it) {
            const json& mapping = it.value();
            if (!mapping.is_object() || !mapping.contains("validated") || !mapping["validated"].is_boolean() || !mapping["validated"].get<bool>()) continue;
            std::string blocked_reason;
            if (is_blocked_control(it.key(), json("On"), blocked_reason)) continue;
            const auto code = mapping.contains("code") ? integer_value(mapping["code"]) : std::nullopt;
            if (!code || *code < 1 || *code > 255 || is_blocked_vcp_code(static_cast<int>(*code), blocked_reason)) continue;
            codes.push_back(static_cast<int>(*code));
        }
    }
    std::sort(codes.begin(), codes.end());
    codes.erase(std::unique(codes.begin(), codes.end()), codes.end());

    json current;
    try { current = hardware_.read(monitor_id, codes); }
    catch (const std::exception& ex) {
        result["error"] = std::string("Falha ao ler o estado atual do monitor: ") + ex.what();
        return result;
    }
    if (!monitor_id_matches(current, monitor_id)) {
        result["error"] = "A leitura retornou outra identidade de monitor; captura cancelada.";
        return result;
    }

    const json display = current.value("display", json::object());
    for (const char* key : { "width", "height", "refresh_num", "refresh_den", "hdr" }) {
        if (display.is_object() && display.contains(key) && !display[key].is_null()) result["display"][key] = display[key];
    }
    if (!result["display"].contains("width") || !result["display"].contains("height") ||
        !result["display"].contains("refresh_num") || !result["display"].contains("refresh_den")) {
        result["omitted"].push_back({ { "control", "display_mode" }, { "reason", "resolução ou frequência atual indisponível" } });
    }
    const json nvidia = current.value("nvidia", json::object());
    if (nvidia_status_ok(nvidia)) {
        for (const char* key : { "bpc", "format", "range" }) {
            if (nvidia.contains(key) && !nvidia[key].is_null()) result["nvidia"][key] = nvidia[key];
        }
    }
    if (result["nvidia"].size() != 3) {
        result["omitted"].push_back({ { "control", "nvidia" }, { "reason", "combinação atual NVIDIA incompleta ou indisponível" } });
        result["nvidia"] = json::object();
    }

    if (per_monitor) {
        for (auto it = per_monitor->begin(); it != per_monitor->end(); ++it) {
            const json& mapping = it.value();
            if (!mapping.is_object() || !mapping.contains("validated") || !mapping["validated"].is_boolean() || !mapping["validated"].get<bool>()) {
                result["omitted"].push_back({ { "control", it.key() }, { "reason", "mapeamento ainda não validado" } });
                continue;
            }
            std::string blocked_reason;
            if (is_blocked_control(it.key(), json("On"), blocked_reason)) {
                result["omitted"].push_back({ { "control", it.key() }, { "reason", "ação reservada para operação manual" } });
                continue;
            }
            const auto code = mapping.contains("code") ? integer_value(mapping["code"]) : std::nullopt;
            if (!code || *code < 1 || *code > 255 || is_blocked_vcp_code(static_cast<int>(*code), blocked_reason)) {
                result["omitted"].push_back({ { "control", it.key() }, { "reason", "código VCP reservado ou inválido" } });
                continue;
            }
            const auto value = read_vcp_current(current, static_cast<int>(*code));
            if (!value) {
                result["omitted"].push_back({ { "control", it.key() }, { "reason", "valor VCP atual não pode ser lido" } });
                continue;
            }
            const auto values = mapping.find("values");
            bool ddc_off = false;
            if ((normalized_name(it.key()) == "ddc" || normalized_name(it.key()) == "ddc_ci" || normalized_name(it.key()) == "ddcci") &&
                values != mapping.end() && values->is_object()) {
                for (auto label = values->begin(); label != values->end(); ++label) {
                    const auto mapped = uint32_value(label.value());
                    if (mapped && *mapped == *value && (lower_ascii(label.key()) == "off" || lower_ascii(label.key()) == "disabled" || lower_ascii(label.key()) == "false")) ddc_off = true;
                }
            }
            if (ddc_off) {
                result["omitted"].push_back({ { "control", it.key() }, { "reason", "DDC/CI desativado não pode ser incluído em um perfil" } });
                continue;
            }
            std::string mapping_error;
            const auto safe_current = mapped_vcp_value(mapping, json(*value), mapping_error);
            if (!safe_current || *safe_current != *value || !is_prevalidated_vcp_value(mapping, *value)) {
                result["omitted"].push_back({ { "control", it.key() }, { "reason", "valor atual fora do domínio validado" } });
                continue;
            }
            result["vcp"][it.key()] = { { "code", static_cast<int>(*code) }, { "value", *value } };
        }
    }

    result["ok"] = true;
    result["complete"] = result["omitted"].empty();
    result["captured_at"] = utc_now();
    return result;
}

ApplyResult ApplyEngine::test_mapping(const std::string& monitor_id, const std::string& control_name, const json& mapping) {
    ApplyResult result;
    MutexGuard lock;
    if (!lock.handle || !lock.acquired || lock.abandoned) {
        result.message = "Não foi possível obter o bloqueio do motor de aplicação.";
        return result;
    }
    if (monitor_id.empty()) {
        result.message = "O monitor precisa estar vinculado antes de validar um controle.";
        return result;
    }
    if (!mapping.is_object() || (mapping.contains("validated") && mapping["validated"].is_boolean() && mapping["validated"].get<bool>())) {
        result.message = "O teste guiado exige um mapeamento pendente com validated=false.";
        return result;
    }
    const MappingEvidence evidence = validate_mapping_evidence(control_name, mapping);
    if (!evidence.valid) {
        result.message = evidence.error;
        return result;
    }
    std::string current_transaction_status;
    const fs::path path = journal_file(root_);
    json prior = load_json_or(path, json::object());
    if (prior.is_object() && is_active_status(prior.value("status", std::string()))) {
        result.transaction_id = prior.value("transaction_id", std::string());
        result.message = "Há outra transação pendente ou aguardando reversão.";
        result.details = prior;
        return result;
    }

    json mappings = load_json_or(root_ / L"mappings.json", json::object());
    const auto per_monitor = get_monitor_mappings(mappings, monitor_id);
    const json* saved_mapping = per_monitor ? find_control_mapping(*per_monitor, control_name) : nullptr;
    if (!saved_mapping || *saved_mapping != mapping) {
        result.message = "Salve primeiro o mapeamento pendente com as observações físicas; o teste não aceitou dados diferentes do arquivo local.";
        return result;
    }

    json monitors;
    try { monitors = monitors_from_probe(hardware_.probe()); }
    catch (const std::exception& ex) {
        result.message = std::string("Falha ao detectar o monitor: ") + ex.what();
        return result;
    }
    bool present = false;
    for (const auto& candidate : monitors) if (monitor_id_matches(candidate, monitor_id)) { present = true; break; }
    if (!present) {
        result.message = "O monitor vinculado não está conectado; nenhum monitor alternativo foi escolhido.";
        return result;
    }

    const json current = hardware_.read(monitor_id, { evidence.code });
    if (!monitor_id_matches(current, monitor_id)) {
        result.message = "A leitura não retornou a identidade exata do monitor vinculado.";
        return result;
    }
    const auto current_value = read_vcp_current(current, evidence.code);
    if (!current_value || (*current_value != evidence.values[0] && *current_value != evidence.values[1])) {
        result.message = "O valor atual não coincide com A ou B observados; altere o OSD manualmente e capture novamente.";
        return result;
    }
    const uint32_t target_value = *current_value == evidence.values[0] ? evidence.values[1] : evidence.values[0];
    std::string target_label;
    for (auto it = mapping["values"].begin(); it != mapping["values"].end(); ++it) {
        const auto value = uint32_value(it.value());
        if (value && *value == target_value) { target_label = it.key(); break; }
    }
    std::string blocked_reason;
    if (is_blocked_control(control_name, json(target_label), blocked_reason) || is_blocked_vcp_code(evidence.code, blocked_reason)) {
        result.message = blocked_reason;
        return result;
    }

    const std::string transaction_id = new_id();
    const DWORD owner_pid = GetCurrentProcessId();
    json rollback = json::object();
    rollback["monitor_id"] = monitor_id;
    rollback["display"] = json::object();
    rollback["nvidia"] = json::object();
    rollback["vcp"][control_name] = {
        { "code", evidence.code },
        { "value", *current_value },
        { "guided_test", true }
    };
    json journal = {
        { "schema_version", 1 }, { "transaction_id", transaction_id }, { "profile_id", "" }, { "monitor_id", monitor_id },
        { "owner_pid", owner_pid }, { "owner_creation", process_creation_time(owner_pid) }, { "automatic", false },
        { "status", "applying" }, { "created_at", utc_now() }, { "confirmation_deadline_ms", uint64_t{0} },
        { "rollback", rollback }, { "before", current },
        { "guided_control", { { "control_name", control_name }, { "code", evidence.code }, { "original_value", *current_value },
                               { "observed_value", target_value }, { "mapping", mapping } }
        }
    };
    try {
        fs::create_directories(root_);
        atomic_json(path, journal);
    } catch (const std::exception& ex) {
        result.message = std::string("Não foi possível salvar o diário de recuperação; nenhum valor foi alterado: ") + ex.what();
        return result;
    }
    if (!launch_watchdog(path, owner_pid, transaction_id)) {
        journal["status"] = "failed";
        journal["error"] = "watchdog process could not be started";
        try { atomic_json(path, journal); } catch (...) {}
        result.message = "O watchdog não pôde iniciar; o teste foi cancelado sem escrever no monitor.";
        result.transaction_id = transaction_id;
        return result;
    }

    Outcome applied;
    try {
        applied = hardware_.set_vcp(monitor_id, evidence.code, target_value);
    } catch (const std::exception& ex) {
        applied = { false, std::string("a escrita do teste lançou uma exceção: ") + ex.what(), json::object() };
    } catch (...) {
        applied = { false, "a escrita do teste lançou uma exceção desconhecida", json::object() };
    }
    if (!applied.ok) {
        journal["status"] = "rolling_back";
        journal["error"] = applied.message;
        try { atomic_json(path, journal); } catch (...) {}
        const Outcome rollback_result = safe_do_restore(hardware_, root_, rollback);
        journal["rollback_result"] = { { "ok", rollback_result.ok }, { "message", rollback_result.message }, { "observed", rollback_result.observed } };
        journal["status"] = rollback_result.ok ? "rolled_back" : "rollback_failed";
        try { atomic_json(path, journal); } catch (...) {}
        result.transaction_id = transaction_id;
        result.message = rollback_result.ok ? "O teste do controle falhou; o valor original foi restaurado." : "O teste do controle falhou e a reversão também falhou; o watchdog continuará tentando.";
        result.details = journal["rollback_result"];
        return result;
    }

    json after;
    try {
        after = hardware_.read(monitor_id, { evidence.code });
    } catch (const std::exception& ex) {
        journal["status"] = "rolling_back";
        journal["error"] = std::string("guided mapping readback threw: ") + ex.what();
        try { atomic_json(path, journal); } catch (...) {}
        const Outcome rollback_result = safe_do_restore(hardware_, root_, rollback);
        journal["rollback_result"] = { { "ok", rollback_result.ok }, { "message", rollback_result.message }, { "observed", rollback_result.observed } };
        journal["status"] = rollback_result.ok ? "rolled_back" : "rollback_failed";
        try { atomic_json(path, journal); } catch (...) {}
        result.transaction_id = transaction_id;
        result.message = rollback_result.ok ? "A leitura de confirmação falhou; o valor original foi restaurado." : "A leitura e a reversão falharam; o watchdog continuará tentando.";
        result.details = journal["rollback_result"];
        return result;
    } catch (...) {
        journal["status"] = "rolling_back";
        journal["error"] = "guided mapping readback threw an unknown exception";
        try { atomic_json(path, journal); } catch (...) {}
        const Outcome rollback_result = safe_do_restore(hardware_, root_, rollback);
        journal["rollback_result"] = { { "ok", rollback_result.ok }, { "message", rollback_result.message }, { "observed", rollback_result.observed } };
        journal["status"] = rollback_result.ok ? "rolled_back" : "rollback_failed";
        try { atomic_json(path, journal); } catch (...) {}
        result.transaction_id = transaction_id;
        result.message = rollback_result.ok ? "A leitura de confirmação falhou; o valor original foi restaurado." : "A leitura e a reversão falharam; o watchdog continuará tentando.";
        result.details = journal["rollback_result"];
        return result;
    }
    const auto after_value = monitor_id_matches(after, monitor_id) ? read_vcp_current(after, evidence.code) : std::nullopt;
    if (!after_value || *after_value != target_value) {
        journal["status"] = "rolling_back";
        journal["error"] = "guided mapping test readback mismatch";
        try { atomic_json(path, journal); } catch (...) {}
        const Outcome rollback_result = safe_do_restore(hardware_, root_, rollback);
        journal["rollback_result"] = { { "ok", rollback_result.ok }, { "message", rollback_result.message }, { "observed", rollback_result.observed } };
        journal["status"] = rollback_result.ok ? "rolled_back" : "rollback_failed";
        try { atomic_json(path, journal); } catch (...) {}
        result.transaction_id = transaction_id;
        result.message = rollback_result.ok ? "A leitura não confirmou o valor testado; o valor original foi restaurado." : "A leitura falhou e a reversão não foi confirmada; o watchdog continuará tentando.";
        result.details = journal["rollback_result"];
        return result;
    }

    journal["after"] = after;
    journal["status"] = "pending";
    journal["confirmation_deadline_ms"] = GetTickCount64() + kConfirmationMs;
    try { atomic_json(path, journal); }
    catch (const std::exception& ex) {
        const Outcome rollback_result = safe_do_restore(hardware_, root_, rollback);
        journal["rollback_result"] = { { "ok", rollback_result.ok }, { "message", rollback_result.message }, { "observed", rollback_result.observed } };
        journal["status"] = rollback_result.ok ? "rolled_back" : "rollback_failed";
        try { atomic_json(path, journal); } catch (...) {}
        result.transaction_id = transaction_id;
        result.message = rollback_result.ok ? std::string("Não foi possível abrir a confirmação; o valor original foi restaurado: ") + ex.what()
                                           : "Não foi possível abrir a confirmação e a reversão falhou; o watchdog continuará tentando.";
        result.details = journal["rollback_result"];
        return result;
    }

    result.ok = true;
    result.confirmation_required = true;
    result.transaction_id = transaction_id;
    result.message = "Valor de teste aplicado. Confirme em até 20 segundos; ao confirmar o mapeamento será validado, caso contrário o valor original será restaurado.";
    result.details = { { "monitor_id", monitor_id }, { "control", control_name }, { "code", evidence.code },
                       { "before", *current_value }, { "test_value", target_value }, { "journal", path.string() } };
    return result;
}

ApplyResult ApplyEngine::apply(const Profile& profile, bool automatic) {
    ApplyResult result;
    MutexGuard lock;
    if (!lock.handle || !lock.acquired) {
        result.message = "Não foi possível obter o bloqueio do motor de aplicação.";
        return result;
    }
    if (lock.abandoned) {
        result.message = "Uma operação anterior foi interrompida; aguarde a recuperação antes de aplicar outro perfil.";
        return result;
    }

    const fs::path journal_path = journal_file(root_);
    json previous = load_json_or(journal_path, json::object());
    if (previous.is_object() && is_active_status(previous.value("status", std::string()))) {
        result.transaction_id = previous.value("transaction_id", std::string());
        result.message = "Há outra aplicação pendente ou aguardando reversão.";
        result.details = previous;
        return result;
    }

    json mappings = load_json_or(root_ / L"mappings.json", json::object());
    json probed;
    try {
        probed = hardware_.probe();
    } catch (const std::exception& ex) {
        result.message = "Não foi possível consultar os monitores conectados.";
        result.details["diagnostic"] = ex.what();
        return result;
    }
    probed = monitors_from_probe(probed);
    if (!probed.is_array()) {
        result.message = "A consulta de monitores retornou um resultado inválido.";
        return result;
    }
    json target = json::object();
    for (const auto& candidate : probed) {
        if (monitor_id_matches(candidate, profile.monitor_id)) {
            target = candidate;
            break;
        }
    }
    if (!monitor_id_matches(target, profile.monitor_id)) {
        result.message = "O monitor físico vinculado ao perfil não está conectado.";
        return result;
    }

    const json initial_preflight = json::object();
    if (automatic) {
        if (!automation_enabled(root_)) {
            result.message = "A aplicação automática está desativada nas configurações.";
            result.details = initial_preflight;
            return result;
        }
        if (!transaction_is_validated(root_, profile, profile.monitor_id, mappings)) {
            result.message = "A aplicação automática exige que este perfil, monitor e conjunto de ajustes sejam confirmados manualmente primeiro.";
            result.details = initial_preflight;
            return result;
        }
    }

    std::vector<int> extra_codes = validated_requested_codes(profile, mappings);
    json snapshot_monitor;
    try {
        snapshot_monitor = hardware_.read(profile.monitor_id, extra_codes);
    } catch (const std::exception& ex) {
        result.message = "Não foi possível ler o estado atual do monitor.";
        result.details["diagnostic"] = ex.what();
        return result;
    }
    if (!monitor_id_matches(snapshot_monitor, profile.monitor_id)) {
        result.message = "A leitura não retornou a identidade exata do monitor vinculado.";
        return result;
    }

    PreparedApply prepared;
    try {
        prepared = prepare_apply(profile, snapshot_monitor, mappings);
    } catch (const std::exception& ex) {
        result.message = "A validação prévia dos ajustes falhou.";
        result.details["diagnostic"] = ex.what();
        return result;
    }
    if (!prepared.valid) {
        result.message = "O perfil foi bloqueado na validação prévia; nenhum ajuste foi enviado ao monitor.";
        result.details = prepared.report;
        return result;
    }

    const auto resolved_bindings = resolved_mapping_bindings(profile, mappings);
    if (!resolved_bindings) {
        result.message = "Não foi possível fixar os códigos e valores do mapeamento validado; nenhum ajuste foi enviado ao monitor.";
        result.details = prepared.report;
        return result;
    }
    const json mapping_bindings = *resolved_bindings;
    const bool already_validated = transaction_is_validated(root_, profile, profile.monitor_id, mappings);
    if (automatic && !already_validated) {
        result.message = "A aplicação automática exige confirmação manual desta combinação exata de perfil.";
        result.details = prepared.report;
        return result;
    }

    const std::string transaction_id = new_id();
    const DWORD owner_pid = GetCurrentProcessId();
    json rollback = make_rollback_snapshot(snapshot_monitor, prepared);
    json journal = {
        { "schema_version", 1 },
        { "transaction_id", transaction_id },
        { "profile_id", profile.id },
        { "monitor_id", profile.monitor_id },
        { "desired", profile.desired },
        { "mapping_bindings", mapping_bindings },
        { "owner_pid", owner_pid },
        { "owner_creation", process_creation_time(owner_pid) },
        { "automatic", automatic },
        { "status", "applying" },
        { "created_at", utc_now() },
        { "confirmation_deadline_ms", uint64_t{0} },
        { "rollback", rollback },
        { "before", snapshot_monitor },
        { "plan", prepared.report.value("plan", json::object()) }
    };
    try {
        fs::create_directories(root_);
        atomic_json(journal_path, journal);
    } catch (const std::exception& ex) {
        result.message = "Não foi possível salvar o diário de recuperação; nenhum ajuste foi enviado ao monitor.";
        result.details["diagnostic"] = ex.what();
        return result;
    }

    if (!launch_watchdog(journal_path, owner_pid, transaction_id)) {
        journal["status"] = "failed";
        journal["error"] = "watchdog process could not be started";
        try { atomic_json(journal_path, journal); } catch (...) {}
        result.message = "O watchdog não pôde iniciar; a aplicação foi cancelada sem enviar ajustes ao monitor.";
        result.transaction_id = transaction_id;
        result.details = journal;
        return result;
    }

    auto persist_journal = [&]() -> bool {
        try { atomic_json(journal_path, journal); return true; }
        catch (const std::exception& ex) { journal["journal_error"] = ex.what(); return false; }
    };
    auto fail_and_rollback = [&](const std::string& message) -> ApplyResult {
        journal["status"] = "rolling_back";
        journal["error"] = message;
        persist_journal();
        Outcome reverted;
        try {
            reverted = safe_do_restore(hardware_, root_, rollback);
        } catch (const std::exception& ex) {
            reverted = { false, std::string("A restauração lançou uma exceção: ") + ex.what(), json::object() };
        } catch (...) {
            reverted = { false, "A restauração lançou uma exceção desconhecida.", json::object() };
        }
        journal["rollback_result"] = { { "ok", reverted.ok }, { "message", reverted.message }, { "observed", reverted.observed } };
        journal["status"] = reverted.ok ? "rolled_back" : "rollback_failed";
        persist_journal();
        ApplyResult failed;
        failed.transaction_id = transaction_id;
        failed.ok = false;
        failed.confirmation_required = false;
        failed.message = reverted.ok ? "A aplicação falhou; o estado anterior foi restaurado e confirmado." :
                                        "A aplicação falhou e a reversão não foi confirmada; o watchdog continuará tentando.";
        failed.details = { { "preflight", prepared.report }, { "failure_detail", message }, { "rollback", journal["rollback_result"] } };
        return failed;
    };

    try {
    const bool hdr_needs_temp_off = prepared.mode_changed && prepared.hdr_known && prepared.hdr_current;
    if (hdr_needs_temp_off) {
        const Outcome off = hardware_.set_hdr(profile.monitor_id, false);
        if (!off.ok) return fail_and_rollback("could not temporarily disable HDR before changing the display mode: " + off.message);
    }

    auto apply_vcp = [&](const VcpChange& change) -> bool {
        const Outcome applied = hardware_.set_vcp(profile.monitor_id, change.code, change.desired);
        if (!applied.ok) {
            journal["failure"] = { { "phase", "vcp:" + change.name }, { "message", applied.message } };
            return false;
        }
        return true;
    };
    for (const auto& change : prepared.vcp) {
        if (!change.dual_mode) continue;
        if (!apply_vcp(change)) return fail_and_rollback("dual-mode setting failed: " + journal["failure"]["message"].get<std::string>());
    }

    if (prepared.mode_changed) {
        json before_mode_probe;
        try {
            before_mode_probe = monitors_from_probe(hardware_.probe());
        } catch (const std::exception& ex) {
            return fail_and_rollback(std::string("não foi possível reenumerar modos antes da troca: ") + ex.what());
        }
        bool exact_target_mode_available = false;
        for (const auto& candidate : before_mode_probe) {
            if (!monitor_id_matches(candidate, profile.monitor_id)) continue;
            const auto width = prepared.display_mode.contains("width") ? integer_value(prepared.display_mode["width"]) : std::nullopt;
            const auto height = prepared.display_mode.contains("height") ? integer_value(prepared.display_mode["height"]) : std::nullopt;
            const auto refresh_num = prepared.display_mode.contains("refresh_num") ? integer_value(prepared.display_mode["refresh_num"]) : std::nullopt;
            const auto refresh_den = prepared.display_mode.contains("refresh_den") ? integer_value(prepared.display_mode["refresh_den"]) : std::nullopt;
            exact_target_mode_available = width && height && refresh_num && refresh_den &&
                object_has_exact_mode(candidate, *width, *height, *refresh_num, *refresh_den);
            break;
        }
        if (!exact_target_mode_available) {
            return fail_and_rollback("o modo solicitado não apareceu na enumeração atual depois de dual_mode; a troca de resolução foi cancelada");
        }
        const Outcome changed = hardware_.set_display(profile.monitor_id, prepared.display_mode);
        if (!changed.ok) return fail_and_rollback("display mode change failed: " + changed.message);
        json after_mode = monitors_from_probe(hardware_.probe());
        bool still_present = false;
        if (after_mode.is_array()) {
            for (const auto& candidate : after_mode) if (monitor_id_matches(candidate, profile.monitor_id)) { still_present = true; break; }
        }
        if (!still_present) return fail_and_rollback("the exact monitor identity disappeared after the mode change");
        snapshot_monitor = hardware_.read(profile.monitor_id, extra_codes);
        if (!monitor_id_matches(snapshot_monitor, profile.monitor_id)) return fail_and_rollback("monitor re-enumeration did not return the exact target identity");
        const PreparedApply after_mode_preflight = prepare_apply(profile, snapshot_monitor, mappings);
        if (!after_mode_preflight.valid) return fail_and_rollback("post-mode capability validation failed: " + after_mode_preflight.report.dump());
        prepared.nvidia = after_mode_preflight.nvidia;
        for (auto& change : prepared.vcp) {
            if (const auto current = read_vcp_current(snapshot_monitor, change.code)) change.current = *current;
        }
    }

    if (!prepared.nvidia.empty()) {
        const Outcome changed = hardware_.set_nvidia(profile.monitor_id, prepared.nvidia);
        if (!changed.ok) return fail_and_rollback("NVIDIA output configuration failed: " + changed.message);
    }

    for (const auto& change : prepared.vcp) {
        if (change.dual_mode) continue;
        if (!apply_vcp(change)) return fail_and_rollback("monitor VCP setting failed: " + journal["failure"]["message"].get<std::string>());
    }

    const bool final_hdr = prepared.hdr_requested ? prepared.hdr_target : prepared.hdr_current;
    const bool hdr_should_apply = prepared.hdr_requested || hdr_needs_temp_off;
    if (hdr_should_apply && prepared.hdr_known && final_hdr != (hdr_needs_temp_off ? false : prepared.hdr_current)) {
        const Outcome changed = hardware_.set_hdr(profile.monitor_id, final_hdr);
        if (!changed.ok) return fail_and_rollback("final HDR setting failed: " + changed.message);
    } else if (prepared.hdr_requested && prepared.hdr_known && final_hdr != prepared.hdr_current && !hdr_needs_temp_off) {
        const Outcome changed = hardware_.set_hdr(profile.monitor_id, final_hdr);
        if (!changed.ok) return fail_and_rollback("HDR setting failed: " + changed.message);
    }

    json after = hardware_.read(profile.monitor_id, extra_codes);
    if (!monitor_id_matches(after, profile.monitor_id)) return fail_and_rollback("readback after apply lost the exact target monitor identity");
    const PreparedApply verify = prepare_apply(profile, after, mappings);
    if (!verify.valid) return fail_and_rollback("readback validation failed: " + verify.report.dump());
    const json requested_display = profile.desired.value("display", json::object());
    if (requested_display.is_object()) {
        for (const char* key : { "width", "height", "refresh_num", "refresh_den" }) {
            const auto desired = requested_display.find(key);
            if (desired != requested_display.end() && !desired->is_null()) {
                const auto actual = after["display"].find(key);
                if (actual == after["display"].end() || !equal_setting(*actual, *desired)) return fail_and_rollback(std::string("display readback mismatch for ") + key);
            }
        }
        if (requested_display.contains("hdr") && !requested_display["hdr"].is_null()) {
            if (!after["display"].contains("hdr") || !equal_setting(after["display"]["hdr"], requested_display["hdr"])) return fail_and_rollback("HDR readback mismatch");
        }
    }
    const json requested_nvidia = profile.desired.value("nvidia", json::object());
    if (requested_nvidia.is_object()) {
        for (const char* key : { "bpc", "format", "range" }) {
            const auto desired = requested_nvidia.find(key);
            if (desired != requested_nvidia.end() && !desired->is_null()) {
                const auto actual = after["nvidia"].find(key);
                if (actual == after["nvidia"].end() || !equal_setting(*actual, *desired)) return fail_and_rollback(std::string("NVIDIA readback mismatch for ") + key);
            }
        }
    }
    for (const auto& change : prepared.vcp) {
        const auto actual = read_vcp_current(after, change.code);
        if (!actual || *actual != change.desired) return fail_and_rollback("VCP readback mismatch for " + change.name);
    }

    const json diff = make_diff_report(prepared.mode_changed ? journal["before"] : journal["before"], after);
    const bool needs_confirmation = !already_validated && !automatic;
    journal["after"] = after;
    journal["diff"] = diff;
    journal["status"] = needs_confirmation ? "pending" : "committed";
    journal["confirmation_deadline_ms"] = needs_confirmation ? (GetTickCount64() + kConfirmationMs) : 0;
    if (!persist_journal()) return fail_and_rollback("transaction journal could not be updated after apply");

    result.ok = true;
    result.confirmation_required = needs_confirmation;
    result.transaction_id = transaction_id;
    result.message = needs_confirmation ? "Configurações aplicadas. Confirme em até 20 segundos ou o watchdog restaurará o estado anterior." : "Configurações aplicadas e verificadas.";
    result.details = { { "preflight", prepared.report }, { "diff", diff }, { "rollback", rollback }, { "journal", journal_path.string() } };
    return result;
    } catch (const std::exception& ex) {
        return fail_and_rollback(std::string("Uma etapa de aplicação lançou uma exceção; a reversão foi iniciada: ") + ex.what());
    } catch (...) {
        return fail_and_rollback("Uma etapa de aplicação lançou uma exceção desconhecida; a reversão foi iniciada.");
    }
}

Outcome ApplyEngine::confirm(const std::string& transaction_id) {
    MutexGuard lock;
    if (!lock.handle || !lock.acquired) return { false, "Não foi possível obter o bloqueio do motor de aplicação.", json::object() };
    if (lock.abandoned) return { false, "Uma operação anterior foi interrompida; o watchdog precisa concluir a recuperação.", json::object() };
    const fs::path path = journal_file(root_);
    json journal = load_json_or(path, json::object());
    if (!journal.is_object() || journal.value("transaction_id", std::string()) != transaction_id) return { false, "O identificador não corresponde à transação atual.", json::object() };
    if (journal.value("status", std::string()) != "pending") return { false, "Esta transação não está aguardando confirmação.", journal };
    const auto deadline = uint64_t_value(journal.value("confirmation_deadline_ms", json(0)));
    if (!deadline || GetTickCount64() >= *deadline) {
        journal["status"] = "rolling_back";
        journal["error"] = "confirmation deadline expired";
        try { atomic_json(path, journal); } catch (...) {}
        const Outcome rollback = safe_do_restore(hardware_, root_, journal.value("rollback", json::object()));
        journal["rollback_result"] = { { "ok", rollback.ok }, { "message", rollback.message }, { "observed", rollback.observed } };
        journal["status"] = rollback.ok ? "rolled_back" : "rollback_failed";
        try { atomic_json(path, journal); } catch (...) {}
        return { false, rollback.ok ? "O prazo de confirmação terminou; o estado anterior foi restaurado." : "O prazo terminou e a reversão não foi confirmada; o watchdog continuará tentando.", journal["rollback_result"] };
    }

    if (journal.contains("guided_control") && journal["guided_control"].is_object()) {
        journal["status"] = "rolling_back";
        journal["guided_confirmation_started_at"] = utc_now();
        try {
            atomic_json(path, journal);
        } catch (const std::exception& ex) {
            return { false, "Não foi possível registrar a confirmação do teste; o watchdog continuará responsável pela restauração.",
                     { { "diagnostic", ex.what() } } };
        }

        const Outcome restoration = safe_do_restore(hardware_, root_, journal.value("rollback", json::object()));
        journal["rollback_result"] = { { "ok", restoration.ok }, { "message", restoration.message }, { "observed", restoration.observed } };
        if (!restoration.ok) {
            journal["status"] = "rollback_failed";
            journal["error"] = "guided confirmation could not restore the original monitor value";
            try { atomic_json(path, journal); } catch (...) {}
            return { false, "A confirmação falhou porque o valor original não foi restaurado; o mapeamento continua bloqueado e o watchdog seguirá tentando.",
                     journal["rollback_result"] };
        }

        journal["status"] = "committed";
        journal["confirmed_at"] = utc_now();
        try {
            atomic_json(path, journal);
        } catch (const std::exception& ex) {
            journal["status"] = "rollback_failed";
            journal["error"] = "original value restored but confirmation journal could not be committed";
            try { atomic_json(path, journal); } catch (...) {}
            return { false, "O valor original foi restaurado, mas não foi possível salvar a confirmação; o watchdog continuará verificando o estado.",
                     { { "diagnostic", ex.what() }, { "restoration", journal["rollback_result"] } } };
        }

        std::string error;
        const bool saved = persist_guided_mapping_validation(root_, journal.value("monitor_id", std::string()), journal["guided_control"], error);
        if (saved) return { true, "Teste confirmado; o valor original foi restaurado e o par observado foi adicionado aos valores permitidos do controle.",
                            { { "validated", true }, { "control", journal["guided_control"].value("control_name", std::string()) } } };
        return { true, std::string("Teste confirmado, mas o mapeamento continua sem validação e a aplicação automática permanece bloqueada: ") + error,
                 { { "validated", false } } };
    }

    journal["status"] = "committed";
    journal["confirmed_at"] = utc_now();
    try {
        atomic_json(path, journal);
    } catch (const std::exception& ex) {
        return { false, "Não foi possível salvar a confirmação; o watchdog continuará responsável pela reversão.", { { "diagnostic", ex.what() } } };
    }

    try {
        Profile profile;
        profile.id = journal.value("profile_id", std::string());
        profile.monitor_id = journal.value("monitor_id", std::string());
        profile.desired = journal.value("desired", json::object());
        const auto bindings = journal.find("mapping_bindings");
        if (bindings == journal.end() || !bindings->is_object()) {
            return { true, "Transação confirmada, mas o diário não contém o vínculo dos mapeamentos usados; a aplicação automática permanece bloqueada.",
                     { { "validated", false } } };
        }
        persist_validation(root_, profile, profile.monitor_id, *bindings);
        return { true, "Transação confirmada; esta combinação exata de perfil foi validada manualmente.", { { "validated", true } } };
    } catch (const std::exception& ex) {
        return { true, "Transação confirmada, mas não foi possível salvar a validação; a aplicação automática continua bloqueada.",
                 { { "validated", false }, { "diagnostic", ex.what() } } };
    }
}

Outcome ApplyEngine::revert(const std::string& transaction_id) {
    MutexGuard lock;
    if (!lock.handle || !lock.acquired) return { false, "Não foi possível obter o bloqueio do motor de aplicação.", json::object() };
    // WAIT_ABANDONED still grants this process the mutex. The on-disk journal
    // is the recovery source of truth after an owner exits while holding it.
    const fs::path path = journal_file(root_);
    json journal = load_json_or(path, json::object());
    if (!journal.is_object() || journal.value("transaction_id", std::string()) != transaction_id) return { false, "O identificador não corresponde à transação atual.", json::object() };
    const std::string status = journal.value("status", std::string());
    if (status != "pending" && status != "applying" && status != "rolling_back" && status != "rollback_failed") {
        return { false, "Esta transação não está aguardando reversão.", journal };
    }
    if (status == "applying") {
        const auto owner = journal_owner(journal);
        const auto creation_it = journal.find("owner_creation");
        const auto expected_creation = creation_it == journal.end() ? std::nullopt : uint64_t_value(*creation_it);
        const bool exact_current_owner = owner && *owner == GetCurrentProcessId() && expected_creation && *expected_creation != 0 &&
                                         current_process_identity(*owner, *expected_creation);
        if (owner && journal_owner_alive(journal, *owner) && !exact_current_owner) {
            return { false, "A aplicação ainda está em andamento no processo proprietário; a recuperação foi bloqueada.", journal };
        }
    }
    const json rollback_snapshot = journal.value("rollback", json::object());
    const std::string journal_monitor = journal.value("monitor_id", std::string());
    const std::string rollback_monitor = rollback_snapshot.is_object()
        ? rollback_snapshot.value("monitor_id", std::string())
        : std::string();
    if (journal_monitor.empty() || rollback_monitor.empty() || journal_monitor != rollback_monitor) {
        return { false, "A identidade do monitor no diário não corresponde ao snapshot; a reversão foi bloqueada.", journal };
    }
    journal["status"] = "rolling_back";
    journal["error"] = "user requested rollback";
    try { atomic_json(path, journal); } catch (...) {}
    const Outcome rollback = safe_do_restore(hardware_, root_, rollback_snapshot);
    journal["rollback_result"] = { { "ok", rollback.ok }, { "message", rollback.message }, { "observed", rollback.observed } };
    journal["status"] = rollback.ok ? "rolled_back" : "rollback_failed";
    try { atomic_json(path, journal); } catch (const std::exception& ex) {
        return { false, "A reversão terminou, mas não foi possível salvar o estado do diário.", { { "diagnostic", ex.what() } } };
    }
    return rollback;
}

Outcome ApplyEngine::restore_snapshot(const json& snapshot) {
    MutexGuard lock;
    if (!lock.handle || !lock.acquired) return { false, "Não foi possível obter o bloqueio para restaurar o estado salvo.", json::object() };
    return safe_do_restore(hardware_, root_, snapshot);
}

int ApplyEngine::watchdog(const fs::path& journal_path, DWORD owner_pid, const std::string& expected_transaction_id) {
    if (journal_path.empty() || owner_pid == 0) return 2;
    NativeHardware hardware;
    int failed_attempts = 0;

    for (;;) {
        MutexGuard lock;
        if (!lock.handle || !lock.acquired) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kWatchdogPollMs));
            continue;
        }
        if (lock.abandoned) {
            // The owner died while holding the lock; the persisted journal is authoritative.
        }
        json journal = load_json_or(journal_path, json::object());
        if (!journal.is_object() || !journal.contains("transaction_id")) return 4;
        if (!expected_transaction_id.empty() && journal.value("transaction_id", std::string()) != expected_transaction_id) return 0;
        const std::string status = journal.value("status", std::string());
        if (status == "committed" || status == "confirmed" || status == "rolled_back" || status == "failed") return 0;
        const bool owner_alive = journal_owner_alive(journal, owner_pid);
        const uint64_t now = GetTickCount64();
        const auto deadline = uint64_t_value(journal.value("confirmation_deadline_ms", json(0)));
        const bool expired = status == "pending" && deadline && now >= *deadline;
        const bool must_recover = status == "rolling_back" || status == "rollback_failed" ||
                                  ((status == "applying" || status == "pending") && !owner_alive) || expired;
        if (!must_recover) {
            lock.acquired = false;
            ReleaseMutex(lock.handle);
            CloseHandle(lock.handle);
            lock.handle = nullptr;
            std::this_thread::sleep_for(std::chrono::milliseconds(kWatchdogPollMs));
            continue;
        }

        journal["status"] = "rolling_back";
        if (expired) journal["error"] = "confirmation deadline expired";
        if (!owner_alive) journal["error"] = "transaction owner exited before completion";
        try { atomic_json(journal_path, journal); } catch (...) {}
        const Outcome rollback = safe_do_restore(hardware, journal_path.parent_path(), journal.value("rollback", json::object()));
        journal["rollback_result"] = { { "ok", rollback.ok }, { "message", rollback.message }, { "observed", rollback.observed } };
        if (rollback.ok) {
            journal["status"] = "rolled_back";
            try { atomic_json(journal_path, journal); } catch (...) { return 5; }
            return 0;
        }

        ++failed_attempts;
        journal["status"] = "rollback_failed";
        journal["watchdog_attempts"] = failed_attempts;
        try { atomic_json(journal_path, journal); } catch (...) {}
        lock.acquired = false;
        ReleaseMutex(lock.handle);
        CloseHandle(lock.handle);
        lock.handle = nullptr;
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    }
}

} // namespace wing
