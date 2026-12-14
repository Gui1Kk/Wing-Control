#include <sdkddkver.h>
#ifdef NTDDI_VERSION
#undef NTDDI_VERSION
#endif
#define NTDDI_VERSION NTDDI_WIN11_GA

#include "wing/hardware.hpp"

#include <initguid.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <ntddvdeo.h>
#include <usbiodef.h>
#include <icm.h>
#include <physicalmonitorenumerationapi.h>
#include <lowlevelmonitorconfigurationapi.h>
#include <nvapi.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cwctype>
#include <iomanip>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace wing {
namespace {

constexpr DWORD kMonitorInterfaceFlags = DIGCF_PRESENT | DIGCF_DEVICEINTERFACE;
constexpr int kKnownVcpCodes[] = { 0x10, 0x12, 0x14, 0x60 };

std::recursive_mutex& backend_mutex() {
    static std::recursive_mutex value;
    return value;
}

std::string hex_byte(unsigned value) {
    char text[3]{};
    sprintf_s(text, "%02X", value & 0xffU);
    return text;
}

std::string hex_u32(std::uint32_t value) {
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setw(8) << std::setfill('0') << value;
    return out.str();
}

std::string hex_u64(std::uint64_t value) {
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

std::wstring lower_wide(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return value;
}

std::string lower_ascii(std::string value) {
    for (char& ch : value) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x80U) ch = static_cast<char>(std::tolower(c));
    }
    return value;
}

bool iequals(const std::wstring& left, const std::wstring& right) {
    return lower_wide(left) == lower_wide(right);
}

std::wstring gdi_leaf(const std::wstring& name) {
    const size_t slash = name.find_last_of(L"\\/");
    return lower_wide(slash == std::wstring::npos ? name : name.substr(slash + 1));
}

std::string windows_error(const std::string& action, DWORD error = GetLastError()) {
    wchar_t* message = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD length = FormatMessageW(flags, nullptr, error, 0, reinterpret_cast<LPWSTR>(&message), 0, nullptr);
    std::string result = action + " (Windows " + std::to_string(error) + ")";
    if (length && message) {
        std::wstring text(message, length);
        while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) text.pop_back();
        result += ": " + narrow(text);
    }
    if (message) LocalFree(message);
    return result;
}

std::uint64_t fnv1a64(const std::wstring& path, const std::vector<BYTE>& edid) {
    std::uint64_t value = 14695981039346656037ULL;
    auto feed = [&value](unsigned char byte) {
        value ^= byte;
        value *= 1099511628211ULL;
    };
    const std::wstring canonical = lower_wide(path);
    for (wchar_t ch : canonical) {
        const std::uint32_t code = static_cast<std::uint32_t>(ch);
        feed(static_cast<unsigned char>(code & 0xffU));
        feed(static_cast<unsigned char>((code >> 8) & 0xffU));
    }
    feed(0);
    // Only immutable EDID identity fields participate in monitor IDs. The
    // timing descriptors and extension blocks can change when the monitor's
    // OSD switches its dual-mode timing profile.
    if (edid.size() >= 16) {
        for (size_t index = 8; index < 16; ++index) feed(edid[index]);
    }
    return value;
}

std::string edid_text(const std::vector<BYTE>& edid) {
    std::string value;
    value.reserve(edid.size() * 2);
    for (BYTE byte : edid) value += hex_byte(byte);
    return value;
}

std::string edid_manufacturer(const std::vector<BYTE>& edid) {
    if (edid.size() < 10) return {};
    const unsigned word = (static_cast<unsigned>(edid[8]) << 8U) | edid[9];
    std::string result;
    for (int shift : { 10, 5, 0 }) {
        const unsigned letter = (word >> shift) & 0x1fU;
        if (letter < 1 || letter > 26) return {};
        result.push_back(static_cast<char>('A' + letter - 1));
    }
    return result;
}

std::string edid_model_name(const std::vector<BYTE>& edid) {
    if (edid.size() < 128) return {};
    for (size_t offset = 54; offset + 18 <= 126; offset += 18) {
        if (edid[offset] == 0 && edid[offset + 1] == 0 && edid[offset + 2] == 0 && edid[offset + 3] == 0xfc) {
            std::string result;
            for (size_t i = offset + 5; i < offset + 18 && edid[i] != 0 && edid[i] != 0x0a && edid[i] != 0x0d; ++i)
                result.push_back(static_cast<char>(edid[i]));
            while (!result.empty() && (result.back() == ' ' || result.back() == '\t')) result.pop_back();
            return result;
        }
    }
    return {};
}

struct MonitorDevice {
    std::wstring interface_path;
    std::wstring instance_id;
    std::wstring friendly_name;
    std::vector<BYTE> edid;
    std::string id;
    std::string edid_name;
    std::string manufacturer;
    std::uint16_t product_code = 0;
    std::uint32_t serial_number = 0;
};

std::wstring registry_property(HDEVINFO set, SP_DEVINFO_DATA& info, DWORD property) {
    DWORD type = 0;
    DWORD bytes = 0;
    SetupDiGetDeviceRegistryPropertyW(set, &info, property, &type, nullptr, 0, &bytes);
    if (bytes == 0) return {};
    std::vector<BYTE> buffer(bytes + sizeof(wchar_t), 0);
    if (!SetupDiGetDeviceRegistryPropertyW(set, &info, property, &type, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr)) return {};
    if (type == REG_MULTI_SZ) {
        const auto* text = reinterpret_cast<const wchar_t*>(buffer.data());
        return text[0] ? std::wstring(text) : std::wstring{};
    }
    const auto* text = reinterpret_cast<const wchar_t*>(buffer.data());
    return text[0] ? std::wstring(text) : std::wstring{};
}

std::vector<MonitorDevice> enumerate_monitor_devices(json& errors) {
    std::vector<MonitorDevice> result;
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_MONITOR, nullptr, nullptr, kMonitorInterfaceFlags);
    if (set == INVALID_HANDLE_VALUE) {
        errors.push_back(windows_error("SetupDiGetClassDevsW(monitor) falhou"));
        return result;
    }
    for (DWORD index = 0;; ++index) {
        SP_DEVICE_INTERFACE_DATA iface{};
        iface.cbSize = sizeof(iface);
        if (!SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVINTERFACE_MONITOR, index, &iface)) {
            const DWORD error = GetLastError();
            if (error != ERROR_NO_MORE_ITEMS) errors.push_back(windows_error("SetupDiEnumDeviceInterfaces(monitor) falhou", error));
            break;
        }
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &required, nullptr);
        if (required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
            errors.push_back("SetupDiGetDeviceInterfaceDetailW(monitor) retornou tamanho invalido");
            continue;
        }
        std::vector<BYTE> detail_buffer(required, 0);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buffer.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA info{};
        info.cbSize = sizeof(info);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, required, nullptr, &info)) {
            errors.push_back(windows_error("SetupDiGetDeviceInterfaceDetailW(monitor) falhou"));
            continue;
        }

        MonitorDevice device;
        device.interface_path = detail->DevicePath;
        device.instance_id = registry_property(set, info, SPDRP_HARDWAREID);
        device.friendly_name = registry_property(set, info, SPDRP_FRIENDLYNAME);
        if (device.friendly_name.empty()) device.friendly_name = registry_property(set, info, SPDRP_DEVICEDESC);
        const std::wstring lower_path = lower_wide(device.interface_path);
        const std::wstring lower_name = lower_wide(device.friendly_name);
        if (lower_path.find(L"parsec") != std::wstring::npos || lower_name.find(L"parsec") != std::wstring::npos) continue;

        HKEY device_key = SetupDiOpenDevRegKey(set, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (device_key != INVALID_HANDLE_VALUE) {
            auto read_edid = [&](HKEY key) {
                DWORD type = 0;
                DWORD bytes = 0;
                if (RegQueryValueExW(key, L"EDID", nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
                    type != REG_BINARY || bytes < 128 || bytes > 128 * 16) return false;
                device.edid.resize(bytes);
                if (RegQueryValueExW(key, L"EDID", nullptr, &type, device.edid.data(), &bytes) != ERROR_SUCCESS || type != REG_BINARY) {
                    device.edid.clear();
                    return false;
                }
                device.edid.resize(bytes);
                return true;
            };
            if (!read_edid(device_key)) {
                HKEY parameters = nullptr;
                if (RegOpenKeyExW(device_key, L"Device Parameters", 0, KEY_READ, &parameters) == ERROR_SUCCESS) {
                    (void)read_edid(parameters);
                    RegCloseKey(parameters);
                }
            }
            RegCloseKey(device_key);
        }
        if (device.edid.size() < 128) {
            errors.push_back("Monitor sem EDID legivel ignorado para evitar identidade instavel: " + narrow(device.interface_path));
            continue;
        }
        device.manufacturer = edid_manufacturer(device.edid);
        device.edid_name = edid_model_name(device.edid);
        device.product_code = static_cast<std::uint16_t>(device.edid[10] | (static_cast<unsigned>(device.edid[11]) << 8U));
        device.serial_number = static_cast<std::uint32_t>(device.edid[12]) |
            (static_cast<std::uint32_t>(device.edid[13]) << 8U) |
            (static_cast<std::uint32_t>(device.edid[14]) << 16U) |
            (static_cast<std::uint32_t>(device.edid[15]) << 24U);
        device.id = "mon-" + hex_u64(fnv1a64(device.interface_path, device.edid));
        result.push_back(std::move(device));
    }
    SetupDiDestroyDeviceInfoList(set);
    std::sort(result.begin(), result.end(), [](const MonitorDevice& a, const MonitorDevice& b) { return a.id < b.id; });
    result.erase(std::unique(result.begin(), result.end(), [](const MonitorDevice& a, const MonitorDevice& b) { return a.id == b.id; }), result.end());
    return result;
}

struct CcdSnapshot {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    json error = nullptr;
};

CcdSnapshot query_active_config() {
    CcdSnapshot snapshot;
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT32 path_count = 0;
        UINT32 mode_count = 0;
        LONG status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
        if (status != ERROR_SUCCESS) {
            snapshot.error = "GetDisplayConfigBufferSizes falhou (" + std::to_string(status) + ")";
            return snapshot;
        }
        snapshot.paths.resize(path_count);
        snapshot.modes.resize(mode_count);
        status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count,
            snapshot.paths.empty() ? nullptr : snapshot.paths.data(), &mode_count,
            snapshot.modes.empty() ? nullptr : snapshot.modes.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER) continue;
        if (status != ERROR_SUCCESS) {
            snapshot.error = "QueryDisplayConfig falhou (" + std::to_string(status) + ")";
            return snapshot;
        }
        snapshot.paths.resize(path_count);
        snapshot.modes.resize(mode_count);
        return snapshot;
    }
    snapshot.error = "QueryDisplayConfig mudou repetidamente durante a leitura";
    return snapshot;
}

struct CcdPath {
    DISPLAYCONFIG_PATH_INFO path{};
    std::wstring monitor_path;
    std::wstring gdi_name;
    std::wstring monitor_name;
};

std::vector<CcdPath> active_path_names(const CcdSnapshot& snapshot, json& errors) {
    std::vector<CcdPath> result;
    if (!snapshot.error.is_null()) {
        errors.push_back(snapshot.error);
        return result;
    }
    for (const auto& path : snapshot.paths) {
        CcdPath entry;
        entry.path = path;
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = path.targetInfo.adapterId;
        target.header.id = path.targetInfo.id;
        const LONG target_status = DisplayConfigGetDeviceInfo(&target.header);
        if (target_status != ERROR_SUCCESS) {
            errors.push_back("DisplayConfigGetDeviceInfo(target) falhou (" + std::to_string(target_status) + ")");
            continue;
        }
        entry.monitor_path = target.monitorDevicePath;
        entry.monitor_name = target.monitorFriendlyDeviceName;
        const std::wstring lower = lower_wide(entry.monitor_path + L" " + entry.monitor_name);
        if (lower.find(L"parsec") != std::wstring::npos || path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED ||
            path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL) continue;

        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = path.sourceInfo.adapterId;
        source.header.id = path.sourceInfo.id;
        const LONG source_status = DisplayConfigGetDeviceInfo(&source.header);
        if (source_status != ERROR_SUCCESS) {
            errors.push_back("DisplayConfigGetDeviceInfo(source) falhou (" + std::to_string(source_status) + ")");
            continue;
        }
        entry.gdi_name = source.viewGdiDeviceName;
        result.push_back(std::move(entry));
    }
    return result;
}

bool monitor_path_matches(const std::wstring& left, const std::wstring& right) {
    if (left.empty() || right.empty()) return false;
    return iequals(left, right);
}

bool query_hdr(const LUID& adapter, UINT32 target_id, bool& supported, bool& enabled, std::string& error) {
#if NTDDI_VERSION >= NTDDI_WIN11_GA
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 info{};
    info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2;
    info.header.size = sizeof(info);
    info.header.adapterId = adapter;
    info.header.id = target_id;
    const LONG status = DisplayConfigGetDeviceInfo(&info.header);
    if (status != ERROR_SUCCESS) {
        error = "HDR Advanced Color Info v2 indisponivel (" + std::to_string(status) + ")";
        return false;
    }
    supported = info.highDynamicRangeSupported != 0;
    enabled = info.highDynamicRangeUserEnabled != 0;
    return true;
#else
    (void)adapter;
    (void)target_id;
    (void)supported;
    (void)enabled;
    error = "SDK sem DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2";
    return false;
#endif
}

std::vector<json> enumerate_modes(const std::wstring& gdi_name, json& errors) {
    std::vector<json> result;
    if (gdi_name.empty()) return result;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    for (DWORD index = 0; EnumDisplaySettingsExW(gdi_name.c_str(), index, &mode, 0); ++index) {
        if (!(mode.dmFields & DM_PELSWIDTH) || !(mode.dmFields & DM_PELSHEIGHT) || mode.dmPelsWidth == 0 || mode.dmPelsHeight == 0) continue;
        DWORD refresh = (mode.dmFields & DM_DISPLAYFREQUENCY) ? mode.dmDisplayFrequency : 0;
        if (refresh == 0 || refresh == 1) refresh = 0;
        result.push_back(json{{"width", mode.dmPelsWidth}, {"height", mode.dmPelsHeight},
            {"refresh_num", refresh ? json(refresh) : json(nullptr)}, {"refresh_den", refresh ? json(1) : json(nullptr)}});
        mode = {};
        mode.dmSize = sizeof(mode);
    }
    std::sort(result.begin(), result.end(), [](const json& a, const json& b) {
        if (a.at("width") != b.at("width")) return a.at("width").get<unsigned>() < b.at("width").get<unsigned>();
        if (a.at("height") != b.at("height")) return a.at("height").get<unsigned>() < b.at("height").get<unsigned>();
        const unsigned ar = a.at("refresh_num").is_number_unsigned() ? a.at("refresh_num").get<unsigned>() : 0;
        const unsigned br = b.at("refresh_num").is_number_unsigned() ? b.at("refresh_num").get<unsigned>() : 0;
        return ar < br;
    });
    result.erase(std::unique(result.begin(), result.end()), result.end());
    if (result.empty()) errors.push_back("EnumDisplaySettingsEx nao retornou modos para " + narrow(gdi_name));
    return result;
}

std::wstring active_color_profile(LUID adapter, UINT32 source_id, COLORPROFILESUBTYPE subtype,
                                  WCS_PROFILE_MANAGEMENT_SCOPE scope, std::string& error) {
    LPWSTR profile = nullptr;
    const HRESULT hr = ColorProfileGetDisplayDefault(scope, adapter, source_id, CPT_ICC, subtype, &profile);
    if (FAILED(hr)) {
        error = "ColorProfileGetDisplayDefault falhou (HRESULT " + std::to_string(static_cast<unsigned long>(hr)) + ")";
        return {};
    }
    std::wstring result = profile ? profile : L"";
    if (profile) LocalFree(profile);
    return result;
}

json query_icc(const CcdPath& path) {
    json result{{"scope", nullptr}, {"standard", nullptr}, {"extended", nullptr}, {"error", nullptr}};
    WCS_PROFILE_MANAGEMENT_SCOPE scope{};
    const HRESULT scope_status = ColorProfileGetDisplayUserScope(path.path.targetInfo.adapterId, path.path.sourceInfo.id, &scope);
    if (FAILED(scope_status)) {
        result["error"] = "ColorProfileGetDisplayUserScope falhou (HRESULT " + std::to_string(static_cast<unsigned long>(scope_status)) + ")";
        return result;
    }
    result["scope"] = (scope == WCS_PROFILE_MANAGEMENT_SCOPE_CURRENT_USER) ? "current_user" : "system_wide";
    std::string error;
    const std::wstring standard = active_color_profile(path.path.targetInfo.adapterId, path.path.sourceInfo.id,
        CPST_STANDARD_DISPLAY_COLOR_MODE, scope, error);
    if (!standard.empty()) result["standard"] = narrow(standard);
    if (!error.empty()) {
        result["error"] = error;
        error.clear();
    }
    const std::wstring extended = active_color_profile(path.path.targetInfo.adapterId, path.path.sourceInfo.id,
        CPST_EXTENDED_DISPLAY_COLOR_MODE, scope, error);
    if (!extended.empty()) result["extended"] = narrow(extended);
    if (!error.empty()) result["error"] = error;
    return result;
}

std::string nvapi_error(NvAPI_Status status) {
    NvAPI_ShortString message{};
    if (NvAPI_GetErrorMessage(status, message) == NVAPI_OK && message[0]) return std::string(message);
    return "NvAPI status " + std::to_string(static_cast<int>(status));
}

bool ensure_nvapi(std::string& error) {
    static std::once_flag once;
    static NvAPI_Status initialization = NVAPI_ERROR;
    std::call_once(once, [] { initialization = NvAPI_Initialize(); });
    if (initialization != NVAPI_OK) {
        error = "NvAPI_Initialize falhou: " + nvapi_error(initialization);
        return false;
    }
    return true;
}

bool find_nv_display(const std::wstring& gdi_name, NvU32& display_id, std::string& error) {
    if (!ensure_nvapi(error)) return false;
    const std::string raw = narrow(gdi_name);
    std::string documented = raw;
    std::string gdi_prefix(2, '\\');
    gdi_prefix += ".\\";
    if (documented.rfind(gdi_prefix, 0) == 0) documented.erase(1, 2); // NvAPI docs use e.g. \\DISPLAY1.
    const std::array<std::string, 3> names{ documented, raw, narrow(gdi_leaf(gdi_name)) };
    std::vector<std::string> unique_names;
    for (const auto& name : names) {
        if (!name.empty() && std::find(unique_names.begin(), unique_names.end(), name) == unique_names.end()) unique_names.push_back(name);
    }
    NvAPI_Status status = NVAPI_NVIDIA_DEVICE_NOT_FOUND;
    for (const auto& name : unique_names) {
        status = NvAPI_DISP_GetDisplayIdByDisplayName(name.c_str(), &display_id);
        if (status == NVAPI_OK) return true;
    }
    error = "NvAPI nao identificou display NVIDIA ativo";
    if (!unique_names.empty()) error += " (" + unique_names.front() + "): " + nvapi_error(status);
    else error += ": nome GDI vazio";
    return false;
}

json nv_color_json(const NV_COLOR_DATA& data) {
    json result{{"status", "ok"}, {"bpc", nullptr}, {"format", nullptr}, {"range", nullptr}, {"error", nullptr}};
    switch (data.data.bpc) {
    case NV_BPC_6: result["bpc"] = 6; break;
    case NV_BPC_8: result["bpc"] = 8; break;
    case NV_BPC_10: result["bpc"] = 10; break;
    case NV_BPC_12: result["bpc"] = 12; break;
    case NV_BPC_16: result["bpc"] = 16; break;
    default: break;
    }
    switch (data.data.colorFormat) {
    case NV_COLOR_FORMAT_RGB: result["format"] = "RGB"; break;
    case NV_COLOR_FORMAT_YUV422: result["format"] = "YUV422"; break;
    case NV_COLOR_FORMAT_YUV444: result["format"] = "YUV444"; break;
    case NV_COLOR_FORMAT_YUV420: result["format"] = "YUV420"; break;
    case NV_COLOR_FORMAT_AUTO: result["format"] = "Auto"; break;
    case NV_COLOR_FORMAT_DEFAULT: result["format"] = "Default"; break;
    default: break;
    }
    switch (data.data.dynamicRange) {
    case NV_DYNAMIC_RANGE_VESA: result["range"] = "Full"; break;
    case NV_DYNAMIC_RANGE_CEA: result["range"] = "Limited"; break;
    case NV_DYNAMIC_RANGE_AUTO: result["range"] = "Auto"; break;
    default: break;
    }
    return result;
}

bool get_nv_color(NvU32 display_id, NV_COLOR_DATA& data, std::string& error) {
    data = {};
    data.version = NV_COLOR_DATA_VER;
    data.size = sizeof(data);
    data.cmd = NV_COLOR_CMD_GET;
    const NvAPI_Status status = NvAPI_Disp_ColorControl(display_id, &data);
    if (status != NVAPI_OK) {
        error = "NvAPI_Disp_ColorControl(GET) falhou: " + nvapi_error(status);
        return false;
    }
    return true;
}

std::string nv_format_name(unsigned format) {
    switch (format) {
    case NV_COLOR_FORMAT_RGB: return "RGB";
    case NV_COLOR_FORMAT_YUV422: return "YUV422";
    case NV_COLOR_FORMAT_YUV444: return "YUV444";
    case NV_COLOR_FORMAT_YUV420: return "YUV420";
    default: return {};
    }
}

void query_nv_supported(NvU32 display_id, json& nvidia) {
    json combinations = json::array();
    bool query_error = false;
    for (const unsigned bpc : { 8U, 10U, 12U }) {
        for (const unsigned format : { static_cast<unsigned>(NV_COLOR_FORMAT_RGB), static_cast<unsigned>(NV_COLOR_FORMAT_YUV422),
                static_cast<unsigned>(NV_COLOR_FORMAT_YUV444), static_cast<unsigned>(NV_COLOR_FORMAT_YUV420) }) {
            for (const unsigned range : { static_cast<unsigned>(NV_DYNAMIC_RANGE_VESA), static_cast<unsigned>(NV_DYNAMIC_RANGE_CEA) }) {
                NV_COLOR_DATA data{};
                data.version = NV_COLOR_DATA_VER;
                data.size = sizeof(data);
                data.cmd = NV_COLOR_CMD_IS_SUPPORTED_COLOR;
                data.data.bpc = bpc == 8 ? NV_BPC_8 : (bpc == 10 ? NV_BPC_10 : NV_BPC_12);
                data.data.colorFormat = static_cast<NvU8>(format);
                data.data.dynamicRange = static_cast<NvU8>(range);
                data.data.colorSelectionPolicy = NV_COLOR_SELECTION_POLICY_USER;
                const NvAPI_Status status = NvAPI_Disp_ColorControl(display_id, &data);
                if (status == NVAPI_OK) {
                    combinations.push_back(json{{"bpc", bpc}, {"format", nv_format_name(format)},
                        {"range", range == NV_DYNAMIC_RANGE_VESA ? "Full" : "Limited"}});
                } else if (status != NVAPI_NOT_SUPPORTED) {
                    query_error = true;
                }
            }
        }
    }
    nvidia["supported"] = json{{"combinations", std::move(combinations)},
        {"query_complete", !query_error}, {"scope", "current_active_display_mode"}};
}

json read_nvidia(const std::wstring& gdi_name) {
    json result{{"status", "unavailable"}, {"bpc", nullptr}, {"format", nullptr}, {"range", nullptr},
        {"supported", json{{"combinations", json::array()}, {"query_complete", false}, {"scope", "current_active_display_mode"}}}, {"error", nullptr}};
    NvU32 display_id = 0;
    std::string error;
    if (!find_nv_display(gdi_name, display_id, error)) {
        result["error"] = error;
        return result;
    }
    NV_COLOR_DATA data{};
    if (!get_nv_color(display_id, data, error)) {
        result["status"] = "error";
        result["error"] = error;
        return result;
    }
    result = nv_color_json(data);
    query_nv_supported(display_id, result);
    return result;
}

struct MonitorHandleList {
    std::vector<PHYSICAL_MONITOR> values;
    ~MonitorHandleList() { if (!values.empty()) DestroyPhysicalMonitors(static_cast<DWORD>(values.size()), values.data()); }
    MonitorHandleList() = default;
    MonitorHandleList(const MonitorHandleList&) = delete;
    MonitorHandleList& operator=(const MonitorHandleList&) = delete;
};

struct MonitorSearch {
    std::wstring name;
    HMONITOR found = nullptr;
};

BOOL CALLBACK find_monitor_callback(HMONITOR monitor, HDC, LPRECT, LPARAM parameter) {
    auto* search = reinterpret_cast<MonitorSearch*>(parameter);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info) && (iequals(info.szDevice, search->name) || gdi_leaf(info.szDevice) == gdi_leaf(search->name))) {
        search->found = monitor;
        return FALSE;
    }
    return TRUE;
}

struct VcpCapabilities {
    std::vector<BYTE> codes;
    std::map<BYTE, std::vector<BYTE>> discrete_values;
};

VcpCapabilities parse_vcp_capabilities(const std::string& capabilities) {
    const std::string text = lower_ascii(capabilities);
    const size_t start = text.find("vcp(");
    VcpCapabilities result;
    if (start == std::string::npos) return result;
    unsigned depth = 1;
    size_t index = start + 4;
    while (index < text.size() && depth > 0) {
        const char ch = text[index];
        if (ch == '(') { ++depth; ++index; continue; }
        if (ch == ')') { --depth; ++index; continue; }
        if (depth == 1 && std::isxdigit(static_cast<unsigned char>(ch))) {
            if (index + 1 < text.size() && std::isxdigit(static_cast<unsigned char>(text[index + 1]))) {
                unsigned parsed = 0;
                const auto parsed_result = std::from_chars(text.data() + index, text.data() + index + 2, parsed, 16);
                const char before = index > 0 ? text[index - 1] : '\0';
                const char after = index + 2 < text.size() ? text[index + 2] : '\0';
                const bool starts_token = before == '\0' || std::isspace(static_cast<unsigned char>(before)) || before == '(' || before == ')';
                const bool ends_token = after == '\0' || std::isspace(static_cast<unsigned char>(after)) || after == '(' || after == ')';
                if (parsed_result.ec == std::errc{} && starts_token && ends_token) {
                    const BYTE code = static_cast<BYTE>(parsed);
                    result.codes.push_back(code);
                    index += 2;
                    size_t value_start = index;
                    while (value_start < text.size() && std::isspace(static_cast<unsigned char>(text[value_start]))) ++value_start;
                    if (value_start < text.size() && text[value_start] == '(') {
                        size_t cursor = value_start + 1;
                        unsigned nested_depth = 1;
                        std::vector<BYTE> values;
                        while (cursor < text.size() && nested_depth > 0) {
                            const char value_char = text[cursor];
                            if (value_char == '(') { ++nested_depth; ++cursor; continue; }
                            if (value_char == ')') { --nested_depth; ++cursor; continue; }
                            if (nested_depth == 1 && std::isxdigit(static_cast<unsigned char>(value_char)) && cursor + 1 < text.size() &&
                                std::isxdigit(static_cast<unsigned char>(text[cursor + 1]))) {
                                unsigned value = 0;
                                const auto value_result = std::from_chars(text.data() + cursor, text.data() + cursor + 2, value, 16);
                                const char value_before = cursor > value_start ? text[cursor - 1] : '(';
                                const char value_after = cursor + 2 < text.size() ? text[cursor + 2] : '\0';
                                const bool value_starts = value_before == '(' || value_before == ')' || std::isspace(static_cast<unsigned char>(value_before));
                                const bool value_ends = value_after == ')' || value_after == '(' || std::isspace(static_cast<unsigned char>(value_after));
                                if (value_result.ec == std::errc{} && value_starts && value_ends) {
                                    values.push_back(static_cast<BYTE>(value));
                                    cursor += 2;
                                    continue;
                                }
                            }
                            ++cursor;
                        }
                        if (!values.empty()) {
                            auto& stored = result.discrete_values[code];
                            stored.insert(stored.end(), values.begin(), values.end());
                            std::sort(stored.begin(), stored.end());
                            stored.erase(std::unique(stored.begin(), stored.end()), stored.end());
                        }
                        index = cursor;
                    }
                    continue;
                }
            }
        }
        ++index;
    }
    std::sort(result.codes.begin(), result.codes.end());
    result.codes.erase(std::unique(result.codes.begin(), result.codes.end()), result.codes.end());
    return result;
}

json vcp_values_json(const VcpCapabilities& capabilities) {
    json values = json::object();
    for (const auto& [code, items] : capabilities.discrete_values) {
        json list = json::array();
        for (BYTE item : items) list.push_back(hex_byte(item));
        values[hex_byte(code)] = std::move(list);
    }
    return values;
}

struct DdcReadResult { bool readable = false; json current = nullptr; json maximum = nullptr; std::string error; };

json read_vcp(const std::wstring& gdi_name, const std::vector<int>& requested, json& capabilities_out) {
    json result = json::object();
    capabilities_out = json{{"ddc_ci", nullptr}, {"string", nullptr}, {"vcp_codes", json::array()},
        {"vcp_values", json::object()}, {"error", nullptr}};
    MonitorSearch search{gdi_name, nullptr};
    const BOOL enumeration_ok = EnumDisplayMonitors(nullptr, nullptr, find_monitor_callback, reinterpret_cast<LPARAM>(&search));
    if (!search.found) {
        capabilities_out["error"] = enumeration_ok ? "HMONITOR nao encontrado para o display ativo" : windows_error("EnumDisplayMonitors falhou");
        for (int code : requested) result[hex_byte(static_cast<unsigned>(code))] = json{{"readable", false}, {"current", nullptr}, {"maximum", nullptr}, {"error", "HMONITOR indisponivel"}};
        return result;
    }
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(search.found, &count) || count == 0 || count > 32) {
        const std::string error = windows_error("GetNumberOfPhysicalMonitorsFromHMONITOR falhou ou retornou quantidade invalida");
        capabilities_out["error"] = error;
        for (int code : requested) result[hex_byte(static_cast<unsigned>(code))] = json{{"readable", false}, {"current", nullptr}, {"maximum", nullptr}, {"error", error}};
        return result;
    }
    MonitorHandleList handles;
    handles.values.resize(count);
    if (!GetPhysicalMonitorsFromHMONITOR(search.found, count, handles.values.data())) {
        const std::string error = windows_error("GetPhysicalMonitorsFromHMONITOR falhou");
        capabilities_out["error"] = error;
        for (int code : requested) result[hex_byte(static_cast<unsigned>(code))] = json{{"readable", false}, {"current", nullptr}, {"maximum", nullptr}, {"error", error}};
        return result;
    }
    for (const auto& physical : handles.values) {
        DWORD caps_length = 0;
        std::string caps_error;
        VcpCapabilities parsed_caps;
        if (GetCapabilitiesStringLength(physical.hPhysicalMonitor, &caps_length) && caps_length > 0 && caps_length <= 65536) {
            std::vector<char> caps(caps_length + 1, '\0');
            if (CapabilitiesRequestAndCapabilitiesReply(physical.hPhysicalMonitor, caps.data(), caps_length)) {
                const size_t length = strnlen_s(caps.data(), caps.size());
                capabilities_out["string"] = std::string(caps.data(), length);
                capabilities_out["ddc_ci"] = true;
                parsed_caps = parse_vcp_capabilities(std::string(caps.data(), length));
                for (BYTE code : parsed_caps.codes) capabilities_out["vcp_codes"].push_back(hex_byte(code));
                capabilities_out["vcp_values"] = vcp_values_json(parsed_caps);
            } else {
                caps_error = windows_error("CapabilitiesRequestAndCapabilitiesReply falhou");
            }
        } else {
            caps_error = windows_error("GetCapabilitiesStringLength indisponivel");
        }
        if (!caps_error.empty()) {
            if (!capabilities_out["error"].is_null()) capabilities_out["error"] = capabilities_out["error"].get<std::string>() + "; " + caps_error;
            else capabilities_out["error"] = caps_error;
        }
        const auto supported_codes = capabilities_out["vcp_codes"].get<std::vector<std::string>>();
        for (int code : requested) {
            if (code < 0 || code > 255) continue;
            const std::string key = hex_byte(static_cast<unsigned>(code));
            if (result.contains(key)) continue;
            const bool caps_present = !capabilities_out["string"].is_null();
            const bool advertised = std::find(supported_codes.begin(), supported_codes.end(), key) != supported_codes.end();
            DdcReadResult value;
            if (caps_present && !advertised) {
                value.error = "VCP nao anunciado nas capabilities do monitor; leitura nao executada";
            } else {
                DWORD current = 0;
                DWORD maximum = 0;
                MC_VCP_CODE_TYPE type{};
                if (GetVCPFeatureAndVCPFeatureReply(physical.hPhysicalMonitor, static_cast<BYTE>(code), &type, &current, &maximum)) {
                    value.readable = true;
                    value.current = current;
                    const bool discrete = parsed_caps.discrete_values.contains(static_cast<BYTE>(code));
                    // MCCS leaves dwMaximumValue undefined for non-continuous VCP features.
                    // Only treat it as a continuous range when a readable capabilities
                    // string confirms this code is advertised and has no discrete list.
                    value.maximum = type == MC_SET_PARAMETER && caps_present && !discrete
                        ? json(maximum)
                        : json(nullptr);
                } else {
                    value.error = windows_error("GetVCPFeatureAndVCPFeatureReply(VCP " + key + ") falhou");
                }
            }
            result[key] = json{{"readable", value.readable}, {"current", value.current}, {"maximum", value.maximum},
                {"error", value.error.empty() ? json(nullptr) : json(value.error)}};
        }
    }
    for (int code : requested) {
        if (code >= 0 && code <= 255) {
            const std::string key = hex_byte(static_cast<unsigned>(code));
            if (!result.contains(key)) result[key] = json{{"readable", false}, {"current", nullptr}, {"maximum", nullptr}, {"error", "Nenhum monitor fisico enumerado"}};
        }
    }
    return result;
}

std::vector<int> requested_vcp(const std::vector<int>& extra) {
    std::vector<int> result(std::begin(kKnownVcpCodes), std::end(kKnownVcpCodes));
    for (int code : extra) {
        if (code >= 0 && code <= 255) result.push_back(code);
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

json make_monitor_record(const MonitorDevice& device, const std::vector<CcdPath>& paths,
                         const std::vector<int>& vcp_codes, json& errors) {
    const auto path = std::find_if(paths.begin(), paths.end(), [&](const CcdPath& candidate) {
        return monitor_path_matches(device.interface_path, candidate.monitor_path);
    });
    json record{{"id", device.id}, {"identity_verified", true}, {"interface_path", narrow(device.interface_path)},
        {"gdi_name", nullptr}, {"name", nullptr}, {"edid", edid_text(device.edid)},
        {"edid_manufacturer", device.manufacturer.empty() ? json(nullptr) : json(device.manufacturer)},
        {"edid_product_code", hex_byte(device.product_code >> 8U) + hex_byte(device.product_code & 0xffU)},
        {"edid_serial_number", device.serial_number == 0 ? json(nullptr) : json(device.serial_number)},
        {"identity_basis", device.serial_number == 0 ? "interface_path+manufacturer+product" : "interface_path+manufacturer+product+serial"},
        {"edid_name", device.edid_name.empty() ? json(nullptr) : json(device.edid_name)},
        {"active", path != paths.end()},
        {"display", json{{"width", nullptr}, {"height", nullptr}, {"refresh_num", nullptr}, {"refresh_den", nullptr},
            {"hdr", nullptr}, {"hdr_supported", nullptr}}},
        {"modes", json::array()},
        {"nvidia", json{{"status", "unavailable"}, {"bpc", nullptr}, {"format", nullptr}, {"range", nullptr},
            {"supported", json{{"combinations", json::array()}, {"query_complete", false}, {"scope", "current_active_display_mode"}}}, {"error", "Monitor inativo"}}},
        {"vcp", json::object()},
        {"capabilities", json::object()},
        {"icc", json{{"scope", nullptr}, {"standard", nullptr}, {"extended", nullptr}, {"error", "Monitor inativo"}}},
        {"errors", json::array()}};
    if (!device.friendly_name.empty()) record["setupapi_name"] = narrow(device.friendly_name);
    if (path == paths.end()) {
        errors.push_back("Monitor identificado por EDID sem caminho de display ativo: " + device.id);
        for (int code : vcp_codes) record["vcp"][hex_byte(static_cast<unsigned>(code))] = json{{"readable", false}, {"current", nullptr}, {"maximum", nullptr}, {"error", "Monitor inativo"}};
        record["capabilities"] = json{{"ddc_ci", nullptr}, {"string", nullptr}, {"vcp_codes", json::array()},
            {"vcp_values", json::object()}, {"error", "Monitor inativo"}};
        return record;
    }
    record["gdi_name"] = narrow(path->gdi_name);
    std::string label = device.edid_name;
    if (label.empty()) label = narrow(path->monitor_name);
    if (label.empty()) label = narrow(device.friendly_name);
    record["name"] = label.empty() ? json("Monitor " + device.id) : json(label);
    record["modes"] = enumerate_modes(path->gdi_name, record["errors"]);

    const DEVMODEW current_mode = [&]() {
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        (void)EnumDisplaySettingsExW(path->gdi_name.c_str(), ENUM_CURRENT_SETTINGS, &mode, 0);
        return mode;
    }();
    if (current_mode.dmPelsWidth && current_mode.dmPelsHeight) {
        record["display"]["width"] = current_mode.dmPelsWidth;
        record["display"]["height"] = current_mode.dmPelsHeight;
        if (current_mode.dmFields & DM_DISPLAYFREQUENCY && current_mode.dmDisplayFrequency > 1) {
            record["display"]["refresh_num"] = current_mode.dmDisplayFrequency;
            record["display"]["refresh_den"] = 1;
        }
    } else {
        record["errors"].push_back(windows_error("EnumDisplaySettingsEx(current) falhou"));
    }
    std::string hdr_error;
    bool hdr_supported = false;
    bool hdr_enabled = false;
    if (query_hdr(path->path.targetInfo.adapterId, path->path.targetInfo.id, hdr_supported, hdr_enabled, hdr_error)) {
        record["display"]["hdr"] = hdr_enabled;
        record["display"]["hdr_supported"] = hdr_supported;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 color_info{};
        color_info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2;
        color_info.header.size = sizeof(color_info);
        color_info.header.adapterId = path->path.targetInfo.adapterId;
        color_info.header.id = path->path.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&color_info.header) == ERROR_SUCCESS) {
            record["display"]["hdr_active_color_mode"] = static_cast<unsigned>(color_info.activeColorMode);
            record["display"]["bits_per_color_channel"] = color_info.bitsPerColorChannel;
        }
    } else {
        record["display"]["hdr"] = nullptr;
        record["display"]["hdr_supported"] = nullptr;
        record["errors"].push_back(hdr_error);
    }
    if (path->path.targetInfo.refreshRate.Numerator && path->path.targetInfo.refreshRate.Denominator) {
        record["display"]["refresh_num"] = path->path.targetInfo.refreshRate.Numerator;
        record["display"]["refresh_den"] = path->path.targetInfo.refreshRate.Denominator;
    }
    record["icc"] = query_icc(*path);
    record["nvidia"] = read_nvidia(path->gdi_name);
    record["vcp"] = read_vcp(path->gdi_name, vcp_codes, record["capabilities"]);
    if (!record["capabilities"]["error"].is_null()) record["errors"].push_back(record["capabilities"]["error"]);
    if (!record["icc"]["error"].is_null()) record["errors"].push_back(record["icc"]["error"]);
    if (!record["nvidia"]["error"].is_null()) record["errors"].push_back(record["nvidia"]["error"]);
    return record;
}

struct MonitorLookup { MonitorDevice device; CcdPath path; };

bool find_monitor(const std::string& id, MonitorLookup& found, std::string& error) {
    json enumeration_errors = json::array();
    const auto devices = enumerate_monitor_devices(enumeration_errors);
    if (!enumeration_errors.empty()) error = enumeration_errors.dump();
    CcdSnapshot snapshot = query_active_config();
    json path_errors = json::array();
    const auto paths = active_path_names(snapshot, path_errors);
    for (const auto& device : devices) {
        if (device.id != id) continue;
        const auto path = std::find_if(paths.begin(), paths.end(), [&](const CcdPath& candidate) {
            return monitor_path_matches(device.interface_path, candidate.monitor_path);
        });
        if (path == paths.end()) {
            error = "Monitor ID reconhecido, mas nao esta ligado a um caminho de display ativo";
            return false;
        }
        found = MonitorLookup{device, *path};
        return true;
    }
    error = "ID de monitor fisico com EDID nao encontrado; a operacao foi bloqueada";
    return false;
}

bool find_physical_monitor(const std::wstring& gdi_name, MonitorHandleList& handles, std::string& error) {
    MonitorSearch search{gdi_name, nullptr};
    const BOOL enumeration_ok = EnumDisplayMonitors(nullptr, nullptr, find_monitor_callback, reinterpret_cast<LPARAM>(&search));
    if (!search.found) {
        error = enumeration_ok ? "HMONITOR nao encontrado para o display" : windows_error("EnumDisplayMonitors falhou");
        return false;
    }
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(search.found, &count) || count == 0 || count > 32) {
        error = windows_error("GetNumberOfPhysicalMonitorsFromHMONITOR falhou");
        return false;
    }
    handles.values.resize(count);
    if (!GetPhysicalMonitorsFromHMONITOR(search.found, count, handles.values.data())) {
        handles.values.clear();
        error = windows_error("GetPhysicalMonitorsFromHMONITOR falhou");
        return false;
    }
    return true;
}

bool supports_vcp(HANDLE physical, BYTE code, DWORD value, bool& is_discrete, std::string& error) {
    DWORD length = 0;
    if (!GetCapabilitiesStringLength(physical, &length) || length == 0 || length > 65536) {
        error = "Capabilities VCP indisponiveis; escrita bloqueada";
        return false;
    }
    std::vector<char> buffer(length + 1, '\0');
    if (!CapabilitiesRequestAndCapabilitiesReply(physical, buffer.data(), length)) {
        error = windows_error("CapabilitiesRequestAndCapabilitiesReply falhou; escrita bloqueada");
        return false;
    }
    const auto capabilities = parse_vcp_capabilities(std::string(buffer.data(), strnlen_s(buffer.data(), buffer.size())));
    if (std::find(capabilities.codes.begin(), capabilities.codes.end(), code) == capabilities.codes.end()) {
        error = "VCP " + hex_byte(code) + " nao anunciado nas capabilities; escrita bloqueada";
        return false;
    }
    const auto values = capabilities.discrete_values.find(code);
    if (values != capabilities.discrete_values.end() && !values->second.empty()) {
        is_discrete = true;
        if (value > 255 || std::find(values->second.begin(), values->second.end(), static_cast<BYTE>(value)) == values->second.end()) {
            error = "Valor VCP nao aparece na lista discreta anunciada pelo monitor";
            return false;
        }
    } else {
        is_discrete = false;
    }
    return true;
}

json enumerate_usb_interfaces(json& errors) {
    json result = json::array();
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_USB_DEVICE, nullptr, nullptr, kMonitorInterfaceFlags);
    if (set == INVALID_HANDLE_VALUE) {
        errors.push_back(windows_error("SetupDiGetClassDevsW(USB) falhou"));
        return result;
    }
    for (DWORD index = 0;; ++index) {
        SP_DEVICE_INTERFACE_DATA iface{};
        iface.cbSize = sizeof(iface);
        if (!SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVINTERFACE_USB_DEVICE, index, &iface)) {
            const DWORD code = GetLastError();
            if (code != ERROR_NO_MORE_ITEMS) errors.push_back(windows_error("SetupDiEnumDeviceInterfaces(USB) falhou", code));
            break;
        }
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &required, nullptr);
        if (!required) continue;
        std::vector<BYTE> detail_buffer(required, 0);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buffer.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA info{};
        info.cbSize = sizeof(info);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, required, nullptr, &info)) {
            errors.push_back(windows_error("SetupDiGetDeviceInterfaceDetailW(USB) falhou"));
            continue;
        }
        const std::wstring description = registry_property(set, info, SPDRP_FRIENDLYNAME).empty()
            ? registry_property(set, info, SPDRP_DEVICEDESC) : registry_property(set, info, SPDRP_FRIENDLYNAME);
        const std::wstring hardware = registry_property(set, info, SPDRP_HARDWAREID);
        const std::wstring manufacturer = registry_property(set, info, SPDRP_MFG);
        const std::wstring class_name = registry_property(set, info, SPDRP_CLASS);
        const std::wstring path = detail->DevicePath;
        result.push_back(json{{"name", description.empty() ? json(nullptr) : json(narrow(description))},
            {"manufacturer", manufacturer.empty() ? json(nullptr) : json(narrow(manufacturer))},
            {"class", class_name.empty() ? json("USB") : json(narrow(class_name))},
            {"hardware_id", hardware.empty() ? json(nullptr) : json(narrow(hardware))},
            {"interface_id", "usb-" + hex_u64(fnv1a64(path, {}))}, {"opened", false}, {"reports_sent", false}});
    }
    SetupDiDestroyDeviceInfoList(set);
    return result;
}

bool number_setting(const json& settings, const char* key, unsigned long& value, std::string& error) {
    if (!settings.contains(key) || settings.at(key).is_null()) return true;
    if (!settings.at(key).is_number_unsigned() && !settings.at(key).is_number_integer()) {
        error = std::string("Campo ") + key + " deve ser inteiro";
        return false;
    }
    const auto signed_value = settings.at(key).get<long long>();
    if (signed_value <= 0 || signed_value > 16384) {
        error = std::string("Campo ") + key + " fora do limite";
        return false;
    }
    value = static_cast<unsigned long>(signed_value);
    return true;
}

bool mode_matches(const json& mode, unsigned long width, unsigned long height, unsigned long refresh_num, unsigned long refresh_den) {
    if (!mode.is_object() || mode.value("width", 0U) != width || mode.value("height", 0U) != height) return false;
    if (refresh_num == 0) return true;
    if (!mode.contains("refresh_num") || !mode.contains("refresh_den") || !mode["refresh_num"].is_number() || !mode["refresh_den"].is_number()) return false;
    const double wanted = static_cast<double>(refresh_num) / static_cast<double>(refresh_den ? refresh_den : 1UL);
    const double actual = static_cast<double>(mode["refresh_num"].get<double>()) / static_cast<double>(mode["refresh_den"].get<double>());
    return std::fabs(wanted - actual) < 0.01;
}

std::string ccd_path_key(const DISPLAYCONFIG_PATH_INFO& path) {
    return std::to_string(path.sourceInfo.adapterId.HighPart) + ":" + std::to_string(path.sourceInfo.adapterId.LowPart) + ":" +
        std::to_string(path.sourceInfo.id) + "->" + std::to_string(path.targetInfo.adapterId.HighPart) + ":" +
        std::to_string(path.targetInfo.adapterId.LowPart) + ":" + std::to_string(path.targetInfo.id);
}

bool same_rational(const DISPLAYCONFIG_RATIONAL& left, const DISPLAYCONFIG_RATIONAL& right) {
    return left.Numerator == right.Numerator && left.Denominator == right.Denominator;
}

bool same_mode_payload(const CcdSnapshot& left_snapshot, const DISPLAYCONFIG_PATH_INFO& left,
                       const CcdSnapshot& right_snapshot, const DISPLAYCONFIG_PATH_INFO& right) {
    const UINT32 left_source_index = left.sourceInfo.modeInfoIdx;
    const UINT32 right_source_index = right.sourceInfo.modeInfoIdx;
    if (left_source_index >= left_snapshot.modes.size() || right_source_index >= right_snapshot.modes.size()) return false;
    const auto& left_source_info = left_snapshot.modes[left_source_index];
    const auto& right_source_info = right_snapshot.modes[right_source_index];
    if (left_source_info.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE || right_source_info.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) return false;
    const auto& left_source = left_source_info.sourceMode;
    const auto& right_source = right_source_info.sourceMode;
    if (left_source.width != right_source.width || left_source.height != right_source.height ||
        left_source.pixelFormat != right_source.pixelFormat || left_source.position.x != right_source.position.x ||
        left_source.position.y != right_source.position.y) return false;

    const UINT32 left_target_index = left.targetInfo.modeInfoIdx;
    const UINT32 right_target_index = right.targetInfo.modeInfoIdx;
    const bool left_has_target = left_target_index < left_snapshot.modes.size() &&
        left_snapshot.modes[left_target_index].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    const bool right_has_target = right_target_index < right_snapshot.modes.size() &&
        right_snapshot.modes[right_target_index].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    if (left_has_target != right_has_target) return false;
    if (!left_has_target) return left_target_index == DISPLAYCONFIG_PATH_MODE_IDX_INVALID && right_target_index == DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    const auto& left_signal = left_snapshot.modes[left_target_index].targetMode.targetVideoSignalInfo;
    const auto& right_signal = right_snapshot.modes[right_target_index].targetMode.targetVideoSignalInfo;
    return left_signal.pixelRate == right_signal.pixelRate && same_rational(left_signal.hSyncFreq, right_signal.hSyncFreq) &&
        same_rational(left_signal.vSyncFreq, right_signal.vSyncFreq) && left_signal.activeSize.cx == right_signal.activeSize.cx &&
        left_signal.activeSize.cy == right_signal.activeSize.cy && left_signal.totalSize.cx == right_signal.totalSize.cx &&
        left_signal.totalSize.cy == right_signal.totalSize.cy && left_signal.videoStandard == right_signal.videoStandard &&
        left_signal.scanLineOrdering == right_signal.scanLineOrdering;
}

bool same_paths_except(const CcdSnapshot& before, const CcdSnapshot& after, const std::string* skipped_key) {
    if (!before.error.is_null() || !after.error.is_null() || before.paths.size() != after.paths.size()) return false;
    for (const auto& original : before.paths) {
        if (skipped_key && ccd_path_key(original) == *skipped_key) continue;
        const auto current = std::find_if(after.paths.begin(), after.paths.end(), [&](const DISPLAYCONFIG_PATH_INFO& candidate) {
            return ccd_path_key(candidate) == ccd_path_key(original);
        });
        if (current == after.paths.end()) return false;
        if (original.flags != current->flags || original.sourceInfo.statusFlags != current->sourceInfo.statusFlags ||
            original.targetInfo.statusFlags != current->targetInfo.statusFlags || original.targetInfo.outputTechnology != current->targetInfo.outputTechnology ||
            original.targetInfo.rotation != current->targetInfo.rotation || original.targetInfo.scaling != current->targetInfo.scaling ||
            !same_rational(original.targetInfo.refreshRate, current->targetInfo.refreshRate) ||
            original.targetInfo.scanLineOrdering != current->targetInfo.scanLineOrdering ||
            !same_mode_payload(before, original, after, *current)) return false;
    }
    return true;
}

unsigned nvidia_bpc_value(const json& nvidia) {
    if (!nvidia.contains("bpc") || nvidia["bpc"].is_null()) return 0;
    if (!nvidia["bpc"].is_number_integer()) throw std::runtime_error("nvidia.bpc precisa ser inteiro");
    const int bpc = nvidia["bpc"].get<int>();
    switch (bpc) {
    case 6: return NV_BPC_6;
    case 8: return NV_BPC_8;
    case 10: return NV_BPC_10;
    case 12: return NV_BPC_12;
    case 16: return NV_BPC_16;
    default: throw std::runtime_error("nvidia.bpc deve ser 6, 8, 10, 12 ou 16");
    }
}

unsigned nvidia_format_value(const json& nvidia) {
    if (!nvidia.contains("format") || nvidia["format"].is_null()) return NV_COLOR_FORMAT_AUTO;
    if (!nvidia["format"].is_string()) throw std::runtime_error("nvidia.format precisa ser texto");
    const std::string format = lower_ascii(nvidia["format"].get<std::string>());
    if (format == "rgb") return NV_COLOR_FORMAT_RGB;
    if (format == "yuv422") return NV_COLOR_FORMAT_YUV422;
    if (format == "yuv444") return NV_COLOR_FORMAT_YUV444;
    if (format == "yuv420") return NV_COLOR_FORMAT_YUV420;
    if (format == "auto" || format == "default") return NV_COLOR_FORMAT_AUTO;
    throw std::runtime_error("nvidia.format deve ser RGB, YUV422, YUV444, YUV420 ou Auto");
}

unsigned nvidia_range_value(const json& nvidia) {
    if (!nvidia.contains("range") || nvidia["range"].is_null()) return NV_DYNAMIC_RANGE_AUTO;
    if (!nvidia["range"].is_string()) throw std::runtime_error("nvidia.range precisa ser texto");
    const std::string range = lower_ascii(nvidia["range"].get<std::string>());
    if (range == "full" || range == "completo") return NV_DYNAMIC_RANGE_VESA;
    if (range == "limited" || range == "limitado") return NV_DYNAMIC_RANGE_CEA;
    if (range == "auto" || range == "default") return NV_DYNAMIC_RANGE_AUTO;
    throw std::runtime_error("nvidia.range deve ser Full, Limited ou Auto");
}

bool nv_color_combination_supported(NvU32 display_id, const NV_COLOR_DATA& desired, std::string& error) {
    NV_COLOR_DATA request{};
    request.version = NV_COLOR_DATA_VER;
    request.size = sizeof(request);
    request.cmd = NV_COLOR_CMD_IS_SUPPORTED_COLOR;
    request.data = desired.data;
    request.data.colorSelectionPolicy = NV_COLOR_SELECTION_POLICY_USER;
    request.data.depth = NV_DESKTOP_COLOR_DEPTH_DEFAULT;
    const NvAPI_Status status = NvAPI_Disp_ColorControl(display_id, &request);
    if (status == NVAPI_OK) return true;
    error = "Combinacao NVAPI nao confirmada como suportada: " + nvapi_error(status);
    return false;
}

} // namespace

json NativeHardware::probe(const std::vector<int>& extra_vcp) {
    std::lock_guard<std::recursive_mutex> guard(backend_mutex());
    json errors = json::array();
    CcdSnapshot snapshot = query_active_config();
    const auto paths = active_path_names(snapshot, errors);
    const auto devices = enumerate_monitor_devices(errors);
    const auto codes = requested_vcp(extra_vcp);
    json monitors = json::array();
    for (const auto& device : devices) monitors.push_back(make_monitor_record(device, paths, codes, errors));
    if (devices.empty() && errors.empty()) errors.push_back("Nenhum monitor com EDID legivel foi identificado");
    json usb_errors = json::array();
    json usb = enumerate_usb_interfaces(usb_errors);
    for (const auto& error : usb_errors) errors.push_back(error);
    return json{{"schema_version", 1}, {"captured_at", utc_now()}, {"monitors", std::move(monitors)},
        {"usb_interfaces", std::move(usb)}, {"errors", std::move(errors)}};
}

json NativeHardware::read(const std::string& monitor_id, const std::vector<int>& extra_vcp) {
    std::lock_guard<std::recursive_mutex> guard(backend_mutex());
    json snapshot = probe(extra_vcp);
    for (const auto& monitor : snapshot["monitors"]) {
        if (monitor.value("id", "") == monitor_id) return monitor;
    }
    throw std::runtime_error("Monitor nao encontrado: " + monitor_id);
}

Outcome NativeHardware::set_display(const std::string& id, const json& settings) {
    std::lock_guard<std::recursive_mutex> guard(backend_mutex());
    if (!settings.is_object()) return {false, "Configuracao de display invalida", {}};
    MonitorLookup monitor;
    std::string error;
    if (!find_monitor(id, monitor, error)) return {false, error, {}};

    unsigned long width = 0, height = 0, refresh_num = 0, refresh_den = 1;
    if (!number_setting(settings, "width", width, error) || !number_setting(settings, "height", height, error) ||
        !number_setting(settings, "refresh_num", refresh_num, error)) return {false, error, {}};
    if (settings.contains("refresh_den") && !settings["refresh_den"].is_null()) {
        if (!settings["refresh_den"].is_number_integer() || settings["refresh_den"].get<long long>() <= 0 || settings["refresh_den"].get<long long>() > 1000000)
            return {false, "refresh_den invalido", {}};
        refresh_den = static_cast<unsigned long>(settings["refresh_den"].get<unsigned long>());
    }
    if (!width || !height) return {false, "Informe width e height", {}};
    if (!settings.contains("refresh_num") || settings["refresh_num"].is_null()) return {false, "Informe refresh_num do modo requerido", {}};
    json mode_errors = json::array();
    const json modes = enumerate_modes(monitor.path.gdi_name, mode_errors);
    const bool mode_listed = std::any_of(modes.begin(), modes.end(), [&](const json& mode) {
        return mode_matches(mode, width, height, refresh_num, refresh_den);
    });
    if (!mode_listed) return {false, "Modo nao retornado por EnumDisplaySettingsEx; alteracao recusada", {}};

    CcdSnapshot before = query_active_config();
    if (!before.error.is_null()) return {false, before.error.get<std::string>(), {}};
    const auto path_it = std::find_if(before.paths.begin(), before.paths.end(), [&](const DISPLAYCONFIG_PATH_INFO& candidate) {
        return candidate.sourceInfo.id == monitor.path.path.sourceInfo.id && candidate.sourceInfo.adapterId.HighPart == monitor.path.path.sourceInfo.adapterId.HighPart &&
            candidate.sourceInfo.adapterId.LowPart == monitor.path.path.sourceInfo.adapterId.LowPart &&
            candidate.targetInfo.id == monitor.path.path.targetInfo.id && candidate.targetInfo.adapterId.HighPart == monitor.path.path.targetInfo.adapterId.HighPart &&
            candidate.targetInfo.adapterId.LowPart == monitor.path.path.targetInfo.adapterId.LowPart;
    });
    if (path_it == before.paths.end()) return {false, "Caminho CCD mudou antes da validacao", {}};
    const std::string selected_key = ccd_path_key(*path_it);
    for (const auto& other_path : before.paths) {
        if (ccd_path_key(other_path) != selected_key && other_path.sourceInfo.id == path_it->sourceInfo.id &&
            other_path.sourceInfo.adapterId.HighPart == path_it->sourceInfo.adapterId.HighPart &&
            other_path.sourceInfo.adapterId.LowPart == path_it->sourceInfo.adapterId.LowPart) {
            return {false, "O caminho CCD compartilha a origem com outro destino (clone); alteracao isolada recusada", {}};
        }
    }
    const size_t path_index = static_cast<size_t>(std::distance(before.paths.begin(), path_it));
    auto candidate_paths = before.paths;
    auto& selected = candidate_paths[path_index];
    if (selected.sourceInfo.modeInfoIdx >= before.modes.size() ||
        before.modes[selected.sourceInfo.modeInfoIdx].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
        return {false, "Modo de origem CCD nao esta disponivel para validacao segura", {}};
    }
    auto candidate_modes = before.modes;
    auto& source_mode = candidate_modes[selected.sourceInfo.modeInfoIdx].sourceMode;
    source_mode.width = static_cast<UINT32>(width);
    source_mode.height = static_cast<UINT32>(height);
    selected.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    selected.targetInfo.refreshRate.Numerator = static_cast<UINT32>(refresh_num);
    selected.targetInfo.refreshRate.Denominator = static_cast<UINT32>(refresh_den);
    selected.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
    const LONG validation = SetDisplayConfig(static_cast<UINT32>(candidate_paths.size()), candidate_paths.data(),
        static_cast<UINT32>(candidate_modes.size()), candidate_modes.data(),
        SDC_VALIDATE | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    if (validation != ERROR_SUCCESS) return {false, "SetDisplayConfig(SDC_VALIDATE) recusou o modo (" + std::to_string(validation) + ")", {}};
    const LONG apply = SetDisplayConfig(static_cast<UINT32>(candidate_paths.size()), candidate_paths.data(),
        static_cast<UINT32>(candidate_modes.size()), candidate_modes.data(),
        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    if (apply != ERROR_SUCCESS) return {false, "SetDisplayConfig(SDC_APPLY) falhou (" + std::to_string(apply) + ")", {}};

    json observed;
    try { observed = read(id); }
    catch (const std::exception& e) { observed = json{{"error", e.what()}}; }
    const CcdSnapshot after_config = query_active_config();
    const bool other_paths_preserved = same_paths_except(before, after_config, &selected_key);
    const bool exact = observed.contains("display") && observed["display"]["width"] == width && observed["display"]["height"] == height &&
        mode_matches(json{{"width", observed["display"]["width"]}, {"height", observed["display"]["height"]},
            {"refresh_num", observed["display"]["refresh_num"]}, {"refresh_den", observed["display"]["refresh_den"]}},
            width, height, refresh_num, refresh_den);
    if (exact && other_paths_preserved) return {true, "Modo aplicado; readback confere e demais caminhos CCD permanecem iguais", observed};
    const UINT32 restore_flags = SDC_USE_SUPPLIED_DISPLAY_CONFIG;
    const LONG restore_validation = SetDisplayConfig(static_cast<UINT32>(before.paths.size()), before.paths.data(),
        static_cast<UINT32>(before.modes.size()), before.modes.data(),
        SDC_VALIDATE | restore_flags);
    LONG restore_apply = ERROR_GEN_FAILURE;
    if (restore_validation == ERROR_SUCCESS) {
        restore_apply = SetDisplayConfig(static_cast<UINT32>(before.paths.size()), before.paths.data(),
            static_cast<UINT32>(before.modes.size()), before.modes.data(),
            SDC_APPLY | restore_flags);
    }
    const CcdSnapshot rollback_readback = query_active_config();
    const bool rollback_verified = same_paths_except(before, rollback_readback, nullptr);
    const std::string reason = !other_paths_preserved ? "Outro caminho CCD mudou ou nao pôde ser conferido" : "Readback nao confirmou o modo pedido";
    std::string rollback_message;
    if (rollback_verified) {
        rollback_message = "configuracao CCD original confirmada por QueryDisplayConfig em todos os caminhos ativos";
    } else if (!rollback_readback.error.is_null()) {
        rollback_message = "restauracao CCD nao confirmada; QueryDisplayConfig falhou e o estado atual dos caminhos/adaptadores permanece incerto (" +
            rollback_readback.error.get<std::string>() + ")";
    } else if (restore_validation != ERROR_SUCCESS) {
        rollback_message = "restauracao CCD nao aplicada porque o snapshot original nao passou em SDC_VALIDATE (" +
            std::to_string(restore_validation) + "); a leitura atual diverge do baseline e a recuperacao permanece incerta";
    } else if (restore_apply != ERROR_SUCCESS) {
        rollback_message = "SetDisplayConfig do rollback falhou (" + std::to_string(restore_apply) +
            "); QueryDisplayConfig diverge do baseline e a recuperacao permanece incerta";
    } else {
        rollback_message = "SetDisplayConfig do rollback retornou sucesso, mas QueryDisplayConfig nao confirmou o baseline; a recuperacao dos outros caminhos/adaptadores permanece incerta";
    }
    observed["_rollback"] = json{{"validation_status", restore_validation},
        {"apply_status", restore_validation == ERROR_SUCCESS ? json(restore_apply) : json(nullptr)},
        {"verified_against_all_active_paths", rollback_verified},
        {"baseline_path_count", before.paths.size()},
        {"readback_path_count", rollback_readback.paths.size()},
        {"query_error", rollback_readback.error}};
    return {false, reason + "; " + rollback_message, observed};
}

Outcome NativeHardware::set_hdr(const std::string& id, bool enabled) {
#if NTDDI_VERSION >= NTDDI_WIN11_GA
    std::lock_guard<std::recursive_mutex> guard(backend_mutex());
    MonitorLookup monitor;
    std::string error;
    if (!find_monitor(id, monitor, error)) return {false, error, {}};
    bool supported = false, current = false;
    if (!query_hdr(monitor.path.path.targetInfo.adapterId, monitor.path.path.targetInfo.id, supported, current, error)) return {false, error, {}};
    if (!supported) return {false, "HDR nao esta anunciado como suportado pelo display ativo", json{{"hdr", current}, {"hdr_supported", false}}};
    DISPLAYCONFIG_SET_HDR_STATE state{};
    state.header.type = DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE;
    state.header.size = sizeof(state);
    state.header.adapterId = monitor.path.path.targetInfo.adapterId;
    state.header.id = monitor.path.path.targetInfo.id;
    state.enableHdr = enabled ? 1U : 0U;
    const LONG status = DisplayConfigSetDeviceInfo(&state.header);
    if (status != ERROR_SUCCESS) return {false, "DisplayConfigSetDeviceInfo(SET_HDR_STATE) falhou (" + std::to_string(status) + ")", {}};
    bool after_supported = false, after_enabled = false;
    if (!query_hdr(monitor.path.path.targetInfo.adapterId, monitor.path.path.targetInfo.id, after_supported, after_enabled, error)) return {false, error, {}};
    return {after_supported && after_enabled == enabled,
        after_supported && after_enabled == enabled ? "Estado HDR confirmado por readback" : "Readback nao confirmou o estado HDR",
        json{{"hdr", after_enabled}, {"hdr_supported", after_supported}}};
#else
    (void)id;
    (void)enabled;
    return {false, "SDK sem API HDR state disponivel", {}};
#endif
}

Outcome NativeHardware::set_nvidia(const std::string& id, const json& settings) {
    std::lock_guard<std::recursive_mutex> guard(backend_mutex());
    if (!settings.is_object()) return {false, "Configuracao NVIDIA invalida", {}};
    MonitorLookup monitor;
    std::string error;
    if (!find_monitor(id, monitor, error)) return {false, error, {}};
    NvU32 display_id = 0;
    if (!find_nv_display(monitor.path.gdi_name, display_id, error)) return {false, error, {}};
    NV_COLOR_DATA current{};
    if (!get_nv_color(display_id, current, error)) return {false, error, {}};
    NV_COLOR_DATA desired = current;
    bool requested = false;
    try {
        if (settings.contains("bpc") && !settings["bpc"].is_null()) {
            const unsigned value = nvidia_bpc_value(settings);
            if (value) desired.data.bpc = static_cast<NV_BPC>(value);
            requested = true;
        }
        if (settings.contains("format") && !settings["format"].is_null()) {
            desired.data.colorFormat = static_cast<NvU8>(nvidia_format_value(settings));
            requested = true;
        }
        if (settings.contains("range") && !settings["range"].is_null()) {
            desired.data.dynamicRange = static_cast<NvU8>(nvidia_range_value(settings));
            requested = true;
        }
    } catch (const std::exception& e) { return {false, e.what(), {}}; }
    if (!requested) return {false, "Nenhum campo NVIDIA foi solicitado", nv_color_json(current)};
    desired.cmd = NV_COLOR_CMD_SET;
    desired.data.colorSelectionPolicy = NV_COLOR_SELECTION_POLICY_USER;
    if (!nv_color_combination_supported(display_id, desired, error)) return {false, error, nv_color_json(current)};
    const NvAPI_Status set_status = NvAPI_Disp_ColorControl(display_id, &desired);
    if (set_status != NVAPI_OK) return {false, "NvAPI_Disp_ColorControl(SET) falhou: " + nvapi_error(set_status), nv_color_json(current)};
    NV_COLOR_DATA after{};
    if (!get_nv_color(display_id, after, error)) return {false, error, nv_color_json(current)};
    const json observed = nv_color_json(after);
    const json expected = nv_color_json(desired);
    const bool exact = (!settings.contains("bpc") || settings["bpc"].is_null() || observed["bpc"] == expected["bpc"]) &&
        (!settings.contains("format") || settings["format"].is_null() || observed["format"] == expected["format"]) &&
        (!settings.contains("range") || settings["range"].is_null() || observed["range"] == expected["range"]);
    return {exact, exact ? "Configuracao NVIDIA confirmada por readback" : "Readback NVIDIA divergiu do valor pedido", observed};
}

Outcome NativeHardware::set_vcp(const std::string& id, int code, std::uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(backend_mutex());
    if (code < 0 || code > 255) return {false, "Codigo VCP fora do intervalo de 0 a 255", {}};
    MonitorLookup monitor;
    std::string error;
    if (!find_monitor(id, monitor, error)) return {false, error, {}};
    MonitorHandleList handles;
    if (!find_physical_monitor(monitor.path.gdi_name, handles, error)) return {false, error, {}};
    const BYTE vcp_code = static_cast<BYTE>(code);
    std::vector<std::string> failures;
    for (const auto& physical : handles.values) {
        bool discrete = false;
        if (!supports_vcp(physical.hPhysicalMonitor, vcp_code, value, discrete, error)) {
            failures.push_back(error);
            continue;
        }
        DWORD current = 0, maximum = 0;
        MC_VCP_CODE_TYPE type{};
        if (!GetVCPFeatureAndVCPFeatureReply(physical.hPhysicalMonitor, vcp_code, &type, &current, &maximum)) {
            failures.push_back(windows_error("GetVCPFeatureAndVCPFeatureReply pre-write falhou"));
            continue;
        }
        if (!discrete && type == MC_SET_PARAMETER && maximum > 0 && value > maximum) {
            failures.push_back("Valor VCP excede maximo anunciado pelo monitor");
            continue;
        }
        if (!SetVCPFeature(physical.hPhysicalMonitor, vcp_code, value)) {
            failures.push_back(windows_error("SetVCPFeature falhou"));
            continue;
        }
        DWORD after = 0, after_maximum = 0;
        MC_VCP_CODE_TYPE after_type{};
        if (!GetVCPFeatureAndVCPFeatureReply(physical.hPhysicalMonitor, vcp_code, &after_type, &after, &after_maximum)) {
            failures.push_back(windows_error("GetVCPFeatureAndVCPFeatureReply readback falhou"));
            continue;
        }
        const bool exact = after == value;
        return {exact, exact ? "VCP aplicado e lido de volta" : "Readback VCP divergiu do valor pedido",
            json{{"code", hex_byte(vcp_code)}, {"current", after},
                {"maximum", after_type == MC_SET_PARAMETER && !discrete ? json(after_maximum) : json(nullptr)}}};
    }
    std::string combined;
    for (const auto& failure : failures) {
        if (!combined.empty()) combined += "; ";
        combined += failure;
    }
    return {false, combined.empty() ? "Nenhum monitor fisico disponivel para VCP" : combined,
        json{{"code", hex_byte(vcp_code)}, {"requested", value}}};
}

} // namespace wing
