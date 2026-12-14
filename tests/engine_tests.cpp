#include "wing/engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace wing;

namespace {

constexpr wchar_t kTestApplyMutexName[] = L"Local\\WingControl.ApplyEngine.v1";
int failures = 0;

void check(bool condition, const char* name) {
    if (!condition) {
        ++failures;
        std::cerr << "ENGINE TEST FAILED: " << name << '\n';
    }
}

template <typename Function>
void run_group(const char* name, Function&& function) {
    const int failures_before = failures;
    try {
        function();
    } catch (const std::exception& ex) {
        ++failures;
        std::cerr << "ENGINE TEST EXCEPTION [" << name << "]: " << ex.what() << '\n';
    } catch (...) {
        ++failures;
        std::cerr << "ENGINE TEST EXCEPTION [" << name << "]: unknown exception\n";
    }
    std::cout << (failures == failures_before ? "PASS" : "FAIL") << " engine " << name << '\n';
}

struct TempRoot {
    fs::path path = fs::temp_directory_path() / (L"WingEngineTests-" + widen(new_id()));
    TempRoot() { fs::create_directories(path); }
    ~TempRoot() { std::error_code ignored; fs::remove_all(path, ignored); }
};

uint64_t current_creation_time() {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
    return (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

json make_monitor() {
    json monitor = json::object();
    monitor["id"] = "DISPLAY#SUPF1234#WINGCONTROL";
    monitor["name"] = "Superframe test display";
    monitor["display"] = { { "width", 1920 }, { "height", 1080 }, { "refresh_num", 60 }, { "refresh_den", 1 },
                           { "hdr", false }, { "hdr_supported", true } };
    monitor["modes"] = json::array({
        { { "width", 1920 }, { "height", 1080 }, { "refresh_num", 60 }, { "refresh_den", 1 } },
        { { "width", 1920 }, { "height", 1080 }, { "refresh_num", 120 }, { "refresh_den", 1 } },
        { { "width", 3840 }, { "height", 2160 }, { "refresh_num", 160 }, { "refresh_den", 1 } }
    });
    monitor["nvidia"] = { { "status", "ok" }, { "bpc", 8 }, { "format", "RGB" }, { "range", "Full" },
                          { "supported", { { "combinations", json::array({
                              { { "bpc", 8 }, { "format", "RGB" }, { "range", "Full" } },
                              { { "bpc", 10 }, { "format", "RGB" }, { "range", "Full" } }
                          }) } } } };
    monitor["vcp"]["10"] = { { "readable", true }, { "current", 50 }, { "maximum", 100 } };
    monitor["vcp"]["12"] = { { "readable", true }, { "current", 50 }, { "maximum", 100 } };
    monitor["vcp"]["14"] = { { "readable", true }, { "current", 1 }, { "maximum", 5 } };
    monitor["vcp"]["20"] = { { "readable", true }, { "current", 0 }, { "maximum", 1 } };
    return monitor;
}

class FakeHardware final : public Hardware {
public:
    json monitor = make_monitor();
    int fail_vcp_code = -1;
    int fail_nvidia = 0;
    int fail_display = 0;
    int throw_vcp_after_write_value = -1;
    bool expose_fhd320_after_dual = false;
    bool inject_vcp_readback_mismatch = false;
    bool mismatch_next_vcp_readback = false;
    std::vector<std::string> writes;

    json probe(const std::vector<int>& = {}) override {
        json record = monitor;
        record.erase("vcp"); // Force the engine to request mapped VCP values through read(extra_vcp).
        return { { "schema_version", 1 }, { "monitors", json::array({ record }) } };
    }

    json read(const std::string& monitor_id, const std::vector<int>& = {}) override {
        if (monitor_id != monitor.value("id", std::string())) return json::object();
        json result = monitor;
        if (mismatch_next_vcp_readback && result.contains("vcp") && result["vcp"].contains("10")) {
            result["vcp"]["10"]["current"] = 77;
            mismatch_next_vcp_readback = false;
        }
        return result;
    }

    Outcome set_display(const std::string& id, const json& settings) override {
        if (id != monitor.value("id", std::string())) return { false, "monitor identity mismatch", {} };
        if (fail_display) return { false, "simulated display failure", {} };
        if (!settings.is_object()) return { false, "invalid display settings", {} };
        writes.push_back("display");
        for (const char* key : { "width", "height", "refresh_num", "refresh_den" }) {
            if (settings.contains(key)) monitor["display"][key] = settings[key];
        }
        return { true, "ok", {} };
    }

    Outcome set_hdr(const std::string& id, bool enabled) override {
        if (id != monitor.value("id", std::string())) return { false, "monitor identity mismatch", {} };
        writes.push_back("hdr");
        monitor["display"]["hdr"] = enabled;
        return { true, "ok", {} };
    }

    Outcome set_nvidia(const std::string& id, const json& settings) override {
        if (id != monitor.value("id", std::string())) return { false, "monitor identity mismatch", {} };
        if (fail_nvidia) return { false, "simulated NVIDIA failure", {} };
        writes.push_back("nvidia");
        for (auto it = settings.begin(); it != settings.end(); ++it) monitor["nvidia"][it.key()] = it.value();
        return { true, "ok", {} };
    }

    Outcome set_vcp(const std::string& id, int code, uint32_t value) override {
        if (id != monitor.value("id", std::string())) return { false, "monitor identity mismatch", {} };
        writes.push_back("vcp:" + std::to_string(code));
        if (code == fail_vcp_code) return { false, "simulated VCP failure", {} };
        const std::string key = code == 0x10 ? "10" : (code == 0x12 ? "12" : (code == 0x14 ? "14" : (code == 0x20 ? "20" : "0")));
        if (!monitor["vcp"].contains(key)) return { false, "unknown fake VCP code", {} };
        monitor["vcp"][key]["current"] = value;
        if (static_cast<int>(value) == throw_vcp_after_write_value) throw std::runtime_error("simulated exception after VCP write");
        if (code == 0x10 && inject_vcp_readback_mismatch) {
            mismatch_next_vcp_readback = true;
            inject_vcp_readback_mismatch = false;
        }
        if (code == 0x20) {
            auto& modes = monitor["modes"];
            if (value == 1 && expose_fhd320_after_dual) {
                bool exists = false;
                for (const auto& mode : modes) if (mode.value("refresh_num", 0) == 320) exists = true;
                if (!exists) modes.push_back({ { "width", 1920 }, { "height", 1080 }, { "refresh_num", 320 }, { "refresh_den", 1 } });
            } else {
                json kept = json::array();
                for (const auto& mode : modes) if (mode.value("refresh_num", 0) != 320) kept.push_back(mode);
                modes = std::move(kept);
            }
        }
        return { true, "ok", {} };
    }
};

Profile brightness_profile(uint32_t value = 60) {
    Profile profile;
    profile.id = new_id();
    profile.name = "Test brightness";
    profile.monitor_id = "DISPLAY#SUPF1234#WINGCONTROL";
    profile.desired = {
        { "display", json::object() }, { "nvidia", json::object() },
        { "monitor", { { "brightness", value } } }, { "icc", nullptr }
    };
    return profile;
}

json brightness_mapping(bool validated = true) {
    return {
        { "code", 0x10 }, { "validated", validated }, { "minimum", 0 }, { "maximum", 100 },
        { "values", { { "50", 50 }, { "60", 60 }, { "75", 75 } } },
        { "validated_values", json::array({ 50, 60 }) }
    };
}

json mappings_file(const json& brightness, const std::string& monitor_id = "DISPLAY#SUPF1234#WINGCONTROL") {
    return { { "schema_version", 1 }, { "monitors", { { monitor_id, { { "brightness", brightness } } } } } };
}

json guided_mapping() {
    return {
        { "code", 0x10 }, { "validated", false }, { "minimum", 0 }, { "maximum", 100 },
        { "values", { { "50", 50 }, { "60", 60 }, { "75", 75 } } },
        { "validated_values", json::array({ 50 }) },
        { "observations", json::array({
            { { "code", 0x10 }, { "before", 50 }, { "after", 60 }, { "utc", "2026-10-02T10:00:00Z" }, { "physical_confirmation", true } },
            { { "code", 0x10 }, { "before", 60 }, { "after", 50 }, { "utc", "2026-10-02T11:00:00Z" }, { "physical_confirmation", true } }
        }) }
    };
}

void save_mapping(const fs::path& root, const json& mapping) {
    atomic_json(root / L"mappings.json", mappings_file(mapping));
}

void test_diff() {
    const json before = json{ { "display", json{ { "width", 1920 }, { "hdr", false } } },
                              { "vcp", json{ { "10", json{ { "current", 50 } } } } } };
    const json after = json{ { "display", json{ { "width", 3840 }, { "hdr", true } } },
                             { "vcp", json{ { "10", json{ { "current", 60 } } } } } };
    const json diff = diff_snapshots(before, after);
    check(diff["display"]["width"]["before"] == 1920 && diff["display"]["width"]["after"] == 3840, "diff compares display mode");
    check(diff["display"]["hdr"]["after"] == true, "diff compares HDR");
    check(diff["vcp"]["10"]["before"] == 50 && diff["vcp"]["10"]["after"] == 60, "diff compares VCP readback");
}

void test_preflight_gates() {
    TempRoot temp;
    FakeHardware hardware;
    ApplyEngine engine(hardware, temp.path);
    save_mapping(temp.path, brightness_mapping(false));
    const json mappings = read_json(temp.path / L"mappings.json");
    const json blocked = engine.preflight(brightness_profile(), hardware.monitor, mappings);
    check(!blocked.value("ok", true), "unvalidated mapping blocks preflight");
    check(blocked["errors"].size() > 0, "unvalidated mapping explains preflight block");

    Profile bad_mode = brightness_profile();
    bad_mode.desired["display"] = { { "width", 1234 }, { "height", 1080 }, { "refresh_num", 60 }, { "refresh_den", 1 } };
    save_mapping(temp.path, brightness_mapping(true));
    const json mode_result = engine.preflight(bad_mode, hardware.monitor, read_json(temp.path / L"mappings.json"));
    check(!mode_result.value("ok", true), "mode absent from enumeration blocks preflight");
    const ApplyResult mode_apply = engine.apply(bad_mode);
    check(!mode_apply.ok && hardware.writes.empty(), "unsupported mode apply is rejected before any hardware write");

    Profile bad_nvidia = brightness_profile();
    bad_nvidia.desired["nvidia"] = { { "bpc", 12 }, { "format", "RGB" }, { "range", "Full" } };
    const json nvidia_result = engine.preflight(bad_nvidia, hardware.monitor, read_json(temp.path / L"mappings.json"));
    check(!nvidia_result.value("ok", true), "unsupported NVIDIA tuple blocks preflight");

    Profile unvalidated_enum = brightness_profile();
    unvalidated_enum.desired["monitor"] = { { "preset", "Movie" } };
    json preset_mapping = { { "code", 0x14 }, { "validated", true },
                           { "values", { { "Standard", 1 }, { "Movie", 2 }, { "Game", 3 } } },
                           { "validated_values", json::array({ 1 }) } };
    const std::string test_monitor_id = hardware.monitor["id"].get<std::string>();
    json preset_mappings = json::object();
    preset_mappings["schema_version"] = 1;
    preset_mappings["monitors"][test_monitor_id]["preset"] = preset_mapping;
    const json enum_result = engine.preflight(unvalidated_enum, hardware.monitor, preset_mappings);
    check(!enum_result.value("ok", true), "enumerated control rejects a mapped value not yet physically tested");

    Profile blocked_input = brightness_profile();
    blocked_input.desired["monitor"] = { { "input_source", "HDMI1" } };
    json input_map = { { "code", 0x60 }, { "validated", true }, { "values", { { "HDMI1", 1 } } }, { "validated_values", json::array({ 1 }) } };
    save_mapping(temp.path, { { "code", 0x10 }, { "validated", true }, { "minimum", 0 }, { "maximum", 100 }, { "values", { { "50", 50 }, { "60", 60 } } }, { "validated_values", json::array({ 50, 60 }) } });
    json input_mappings = mappings_file(input_map);
    const json input_result = engine.preflight(blocked_input, hardware.monitor, input_mappings);
    check(!input_result.value("ok", true), "input selection VCP 0x60 remains blocked");

    Profile null_default;
    null_default.id = new_id();
    null_default.name = "Null defaults";
    null_default.monitor_id = hardware.monitor["id"].get<std::string>();
    null_default.desired = { { "display", nullptr }, { "nvidia", nullptr }, { "monitor", nullptr }, { "icc", nullptr } };
    const json null_report = engine.preflight(null_default, hardware.monitor, json::object());
    check(null_report.value("ok", false), "null profile fields including ICC are accepted and preserved");
    null_default.desired["icc"] = "custom.icc";
    check(!engine.preflight(null_default, hardware.monitor, json::object()).value("ok", true), "non-null ICC is blocked until support exists");
}

void test_apply_and_confirm() {
    TempRoot temp;
    FakeHardware hardware;
    save_mapping(temp.path, brightness_mapping(true));
    ApplyEngine engine(hardware, temp.path);
    const ApplyResult applied = engine.apply(brightness_profile());
    check(applied.ok && applied.confirmation_required, "manual apply enters 20-second confirmation state");
    check(hardware.monitor["vcp"]["10"]["current"] == 60, "fake VCP receives requested setting");
    check(applied.details.contains("rollback") && applied.details["rollback"]["vcp"]["brightness"]["value"] == 50,
          "apply result exposes canonical rollback snapshot");
    const Outcome confirmed = engine.confirm(applied.transaction_id);
    check(confirmed.ok, "manual confirmation succeeds");
    const json validations = read_json(temp.path / L"validations.json");
    check(validations["combinations"].size() == 1 && validations["combinations"][0]["validated"].get<bool>(),
          "manual confirmation stores the exact profile combination");
}

void test_apply_rollback_after_partial_write() {
    TempRoot temp;
    FakeHardware hardware;
    hardware.fail_vcp_code = 0x10;
    save_mapping(temp.path, brightness_mapping(true));
    ApplyEngine engine(hardware, temp.path);
    Profile profile = brightness_profile();
    profile.desired["display"] = { { "width", 1920 }, { "height", 1080 }, { "refresh_num", 120 }, { "refresh_den", 1 } };
    const ApplyResult result = engine.apply(profile);
    check(!result.ok, "VCP failure reports apply failure");
    check(hardware.monitor["display"]["refresh_num"] == 60, "partial display write was rolled back");
    check(std::count(hardware.writes.begin(), hardware.writes.end(), "display") == 2, "rollback reapplied original display mode");
    const json journal = read_json(temp.path / L"apply_journal.json");
    check(journal.value("status", std::string()) == "rolled_back", "journal records completed rollback");
}

void test_dual_mode_reenumeration_gate() {
    TempRoot temp;
    FakeHardware hardware;
    json dual_mapping = {
        { "code", 0x20 }, { "validated", true }, { "values", { { "UHD160", 0 }, { "FHD320", 1 } } },
        { "validated_values", json::array({ 0, 1 }) }
    };
    const std::string monitor_id = hardware.monitor["id"].get<std::string>();
    json mappings = { { "schema_version", 1 }, { "monitors", { { monitor_id, { { "dual_mode", dual_mapping } } } } } };
    atomic_json(temp.path / L"mappings.json", mappings);
    ApplyEngine engine(hardware, temp.path);
    Profile profile;
    profile.id = new_id();
    profile.name = "FHD 320";
    profile.monitor_id = monitor_id;
    profile.desired = {
        { "display", { { "width", 1920 }, { "height", 1080 }, { "refresh_num", 320 }, { "refresh_den", 1 } } },
        { "nvidia", nullptr }, { "monitor", { { "dual_mode", "FHD320" } } }, { "icc", nullptr }
    };
    const json preflight = engine.preflight(profile, hardware.monitor, mappings);
    check(preflight.value("ok", false), "missing FHD 320 mode is deferred only with a validated dual_mode change");

    const ApplyResult rejected = engine.apply(profile);
    check(!rejected.ok, "mode remains unavailable after dual_mode and apply is rolled back");
    check(std::count(hardware.writes.begin(), hardware.writes.end(), "display") == 0,
          "set_display is never called when post-dual enumeration omits the requested mode");
    check(hardware.monitor["vcp"]["20"]["current"] == 0, "failed mode exposure restores the prior dual_mode setting");

    hardware.expose_fhd320_after_dual = true;
    const ApplyResult exposed = engine.apply(profile);
    check(exposed.ok && hardware.monitor["display"]["refresh_num"] == 320,
          "FHD 320 is applied only after dual_mode exposes it in a fresh enumeration");
}

void test_readback_mismatch_rolls_back() {
    TempRoot temp;
    FakeHardware hardware;
    hardware.inject_vcp_readback_mismatch = true;
    save_mapping(temp.path, brightness_mapping(true));
    ApplyEngine engine(hardware, temp.path);
    const ApplyResult result = engine.apply(brightness_profile());
    check(!result.ok, "mismatched VCP readback does not report success");
    check(hardware.monitor["vcp"]["10"]["current"] == 50, "readback mismatch triggers rollback to the saved value");
    check(read_json(temp.path / L"apply_journal.json").value("status", std::string()) == "rolled_back",
          "readback mismatch is journaled as rolled back");
}

void test_auto_and_timeout_rollback() {
    {
        TempRoot temp;
        FakeHardware hardware;
        save_mapping(temp.path, brightness_mapping(true));
        atomic_json(temp.path / L"config.json", { { "schema_version", 1 }, { "automation", true }, { "rules", json::array() }, { "selected_monitor_id", nullptr } });
        ApplyEngine engine(hardware, temp.path);
        const ApplyResult result = engine.apply(brightness_profile(), true);
        check(!result.ok && hardware.writes.empty(), "auto apply without exact prior validation performs no writes");
    }
    {
        TempRoot temp;
        FakeHardware hardware;
        save_mapping(temp.path, brightness_mapping(true));
        ApplyEngine engine(hardware, temp.path);
        const ApplyResult applied = engine.apply(brightness_profile());
        check(applied.ok && applied.confirmation_required, "timeout test apply enters pending state");
        json journal = read_json(temp.path / L"apply_journal.json");
        journal["confirmation_deadline_ms"] = 0;
        atomic_json(temp.path / L"apply_journal.json", journal);
        const Outcome expired = engine.confirm(applied.transaction_id);
        check(!expired.ok, "expired confirmation is rejected");
        check(hardware.monitor["vcp"]["10"]["current"] == 50, "simulated timeout restores prior VCP value");
        check(read_json(temp.path / L"apply_journal.json").value("status", std::string()) == "rolled_back", "timeout rollback is persisted");
    }
}

void test_validation_tracks_resolved_mappings() {
    const auto enable_automation = [](const fs::path& root) {
        atomic_json(root / L"config.json", { { "schema_version", 1 }, { "automation", true },
                                                { "rules", json::array() }, { "selected_monitor_id", nullptr } });
    };
    {
        TempRoot temp;
        FakeHardware hardware;
        const std::string monitor_id = hardware.monitor["id"].get<std::string>();
        json mapping = { { "code", 0x14 }, { "validated", true },
                         { "values", { { "Off", 1 }, { "Standard", 2 }, { "Vivid", 3 } } },
                         { "validated_values", json::array({ 1, 2, 3 }) } };
        atomic_json(temp.path / L"mappings.json", { { "schema_version", 1 },
                     { "monitors", { { monitor_id, { { "preset", mapping } } } } } });
        Profile profile;
        profile.id = new_id();
        profile.name = "Test preset";
        profile.monitor_id = monitor_id;
        profile.desired = { { "display", json::object() }, { "nvidia", json::object() },
                            { "monitor", { { "preset", "Off" } } }, { "icc", nullptr } };
        ApplyEngine engine(hardware, temp.path);
        const ApplyResult applied = engine.apply(profile);
        check(applied.ok && applied.confirmation_required, "mapping-binding fixture reaches manual confirmation");
        check(engine.confirm(applied.transaction_id).ok, "mapping-binding fixture stores manual validation");
        const json validations = read_json(temp.path / L"validations.json");
        check(validations["combinations"][0].contains("mapping_bindings") &&
              validations["combinations"][0]["mapping_bindings"]["preset"]["code"] == 0x14 &&
              validations["combinations"][0]["mapping_bindings"]["preset"]["value"] == 1,
              "manual validation records the resolved control code and numeric value");

        mapping["values"]["Off"] = 2;
        atomic_json(temp.path / L"mappings.json", { { "schema_version", 1 },
                     { "monitors", { { monitor_id, { { "preset", mapping } } } } } });
        enable_automation(temp.path);
        hardware.writes.clear();
        const ApplyResult changed_value = engine.apply(profile, true);
        check(!changed_value.ok && hardware.writes.empty(), "automatic apply rejects Off after its resolved numeric value changes");

        mapping["code"] = 0x12;
        mapping["values"]["Off"] = 1;
        atomic_json(temp.path / L"mappings.json", { { "schema_version", 1 },
                     { "monitors", { { monitor_id, { { "preset", mapping } } } } } });
        const ApplyResult changed_code = engine.apply(profile, true);
        check(!changed_code.ok && hardware.writes.empty(), "automatic apply rejects a changed preset VCP code");
    }
    {
        TempRoot temp;
        FakeHardware hardware;
        const std::string monitor_id = hardware.monitor["id"].get<std::string>();
        json mapping = { { "code", 0x14 }, { "validated", true },
                         { "values", { { "Off", 1 }, { "Standard", 2 }, { "Vivid", 3 } } },
                         { "validated_values", json::array({ 1, 2, 3 }) } };
        atomic_json(temp.path / L"mappings.json", { { "schema_version", 1 },
                     { "monitors", { { monitor_id, { { "preset", mapping } } } } } });
        Profile profile;
        profile.id = new_id();
        profile.name = "Test preset";
        profile.monitor_id = monitor_id;
        profile.desired = { { "display", json::object() }, { "nvidia", json::object() },
                            { "monitor", { { "preset", "Off" } } }, { "icc", nullptr } };
        ApplyEngine engine(hardware, temp.path);
        const ApplyResult applied = engine.apply(profile);
        check(applied.ok && engine.confirm(applied.transaction_id).ok, "unchanged mapping fixture is manually validated");
        mapping["values"]["New unused option"] = 4;
        atomic_json(temp.path / L"mappings.json", { { "schema_version", 1 },
                     { "monitors", { { monitor_id, { { "preset", mapping } } } } } });
        enable_automation(temp.path);
        hardware.writes.clear();
        const ApplyResult automatic = engine.apply(profile, true);
        check(automatic.ok, "adding an unused option does not invalidate a previously tested combination");
        check(hardware.writes.empty(), "unchanged automatically validated state remains a no-op");
    }
    {
        TempRoot temp;
        FakeHardware hardware;
        save_mapping(temp.path, brightness_mapping(true));
        Profile profile = brightness_profile(60);
        atomic_json(temp.path / L"validations.json", {
            { "schema_version", 1 },
            { "combinations", json::array({ {
                { "monitor_id", profile.monitor_id }, { "profile_id", profile.id }, { "desired", profile.desired },
                { "validated", true }, { "validated_at", "legacy" }
            } }) }
        });
        enable_automation(temp.path);
        ApplyEngine engine(hardware, temp.path);
        const ApplyResult legacy = engine.apply(profile, true);
        check(!legacy.ok && hardware.writes.empty(), "legacy validation without mapping bindings requires manual validation again");
    }
}

void test_guided_mapping_confirmation_and_timeout() {
    {
        TempRoot temp;
        FakeHardware hardware;
        const json mapping = guided_mapping();
        save_mapping(temp.path, mapping);
        ApplyEngine engine(hardware, temp.path);
        const ApplyResult tested = engine.test_mapping(hardware.monitor["id"].get<std::string>(), "brightness", mapping);
        check(tested.ok && tested.confirmation_required, "guided mapping test applies only observed alternate value");
        check(hardware.monitor["vcp"]["10"]["current"] == 60, "guided mapping test writes observed value 60");
        const Outcome confirmed = engine.confirm(tested.transaction_id);
        check(confirmed.ok && confirmed.observed.value("validated", false), "guided confirmation validates the observed pair");
        check(hardware.monitor["vcp"]["10"]["current"] == 50, "guided confirmation restores and verifies the original value");
        const json saved = read_json(temp.path / L"mappings.json");
        const json& brightness = saved["monitors"][hardware.monitor["id"].get<std::string>()]["brightness"];
        check(brightness.value("validated", false), "confirmed map is marked validated");
        check(brightness["validated_values"] == json::array({ 50, 60 }), "validated values preserve prior values and add the tested pair");

        json next_pair = brightness;
        next_pair["validated"] = false;
        next_pair["observations"].push_back({ { "code", 0x10 }, { "before", 60 }, { "after", 75 },
                                               { "utc", "2026-10-02T12:00:00Z" }, { "physical_confirmation", true } });
        next_pair["observations"].push_back({ { "code", 0x10 }, { "before", 75 }, { "after", 60 },
                                               { "utc", "2026-10-02T13:00:00Z" }, { "physical_confirmation", true } });
        // Simulate the user's manual OSD selection of a value in the next observed pair.
        hardware.monitor["vcp"]["10"]["current"] = 60;
        save_mapping(temp.path, next_pair);
        const ApplyResult tested_next = engine.test_mapping(hardware.monitor["id"].get<std::string>(), "brightness", next_pair);
        check(tested_next.ok, "a later A/B pair can be validated without discarding prior validated values");
        const Outcome confirmed_next = engine.confirm(tested_next.transaction_id);
        check(confirmed_next.ok, "incremental control value confirmation succeeds");
        check(hardware.monitor["vcp"]["10"]["current"] == 60, "incremental confirmation returns to the original value for that test");
        const json after_next = read_json(temp.path / L"mappings.json");
        const json& values_after_next = after_next["monitors"][hardware.monitor["id"].get<std::string>()]["brightness"]["validated_values"];
        check(values_after_next == json::array({ 50, 60, 75 }), "incremental confirmation retains previous values and adds the new observed pair");
    }
    {
        TempRoot temp;
        FakeHardware hardware;
        const json mapping = guided_mapping();
        save_mapping(temp.path, mapping);
        ApplyEngine engine(hardware, temp.path);
        const ApplyResult tested = engine.test_mapping(hardware.monitor["id"].get<std::string>(), "brightness", mapping);
        hardware.fail_vcp_code = 0x10;
        const Outcome confirmation = engine.confirm(tested.transaction_id);
        check(!confirmation.ok, "guided confirmation fails when the original value cannot be restored");
        const json saved = read_json(temp.path / L"mappings.json");
        check(!saved["monitors"][hardware.monitor["id"].get<std::string>()]["brightness"].value("validated", true),
              "failed guided restoration never validates the mapping");
        check(read_json(temp.path / L"apply_journal.json").value("status", std::string()) == "rollback_failed",
              "failed guided restoration remains recoverable in the journal");
    }
    {
        TempRoot temp;
        FakeHardware hardware;
        const json mapping = guided_mapping();
        save_mapping(temp.path, mapping);
        ApplyEngine engine(hardware, temp.path);
        const ApplyResult tested = engine.test_mapping(hardware.monitor["id"].get<std::string>(), "brightness", mapping);
        json journal = read_json(temp.path / L"apply_journal.json");
        journal["confirmation_deadline_ms"] = 0;
        atomic_json(temp.path / L"apply_journal.json", journal);
        const Outcome expired = engine.confirm(tested.transaction_id);
        check(!expired.ok, "guided mapping timeout is rejected");
        check(hardware.monitor["vcp"]["10"]["current"] == 50, "guided mapping timeout restores original VCP value");
        const json saved = read_json(temp.path / L"mappings.json");
        check(!saved["monitors"][hardware.monitor["id"].get<std::string>()]["brightness"].value("validated", true),
              "unconfirmed guided mapping stays unvalidated");
    }
}

void test_capture_and_noop_restore() {
    TempRoot temp;
    FakeHardware hardware;
    save_mapping(temp.path, brightness_mapping(true));
    ApplyEngine engine(hardware, temp.path);
    const json captured = engine.capture_snapshot(hardware.monitor["id"].get<std::string>());
    check(captured.value("ok", false) && captured.contains("monitor_id") && captured["vcp"]["brightness"]["value"] == 50,
          "capture_snapshot returns canonical display/NVIDIA/VCP baseline");

    hardware.writes.clear();
    hardware.monitor["display"]["hdr"] = true;
    json same = { { "monitor_id", hardware.monitor["id"] },
                  { "display", { { "width", 1920 }, { "height", 1080 }, { "refresh_num", 60 }, { "refresh_den", 1 }, { "hdr", true } } },
                  { "nvidia", { { "bpc", 8 }, { "format", "RGB" }, { "range", "Full" } } },
                  { "vcp", { { "brightness", { { "code", 0x10 }, { "value", 50 } } } } } };
    const Outcome restored = engine.restore_snapshot(same);
    check(restored.ok, "no-op restore verifies current snapshot");
    check(hardware.writes.empty(), "no-op restore performs no hardware writes or HDR flicker");
}

void test_revert_recovers_abandoned_journal() {
    {
        TempRoot temp;
        FakeHardware hardware;
        save_mapping(temp.path, brightness_mapping(true));
        hardware.monitor["vcp"]["10"]["current"] = 60;
        const std::string monitor_id = hardware.monitor["id"].get<std::string>();
        const json rollback = {
            { "monitor_id", monitor_id },
            { "display", json::object() },
            { "nvidia", json::object() },
            { "vcp", json{ { "brightness", json{ { "code", 0x10 }, { "value", 50 } } } } }
        };
        const std::string transaction_id = "abandoned-apply";
        atomic_json(temp.path / L"apply_journal.json", {
            { "schema_version", 1 }, { "transaction_id", transaction_id }, { "monitor_id", monitor_id },
            { "owner_pid", 0x7fffffffu }, { "owner_creation", 0 }, { "status", "applying" },
            { "rollback", rollback }
        });

        ApplyEngine engine(hardware, temp.path);
        const Outcome recovered = engine.revert(transaction_id);
        check(recovered.ok, "revert recovers an applying journal after its owner exited");
        check(hardware.monitor["vcp"]["10"]["current"] == 50, "abandoned journal restores its saved VCP value");
        check(hardware.writes == std::vector<std::string>{ "vcp:16" }, "recovery writes only the exact saved monitor control");
        const json journal = read_json(temp.path / L"apply_journal.json");
        check(journal.value("status", std::string()) == "rolled_back", "abandoned journal recovery is persisted as complete");
    }
    {
        TempRoot temp;
        FakeHardware hardware;
        const std::string monitor_id = hardware.monitor["id"].get<std::string>();
        const json rollback = {
            { "monitor_id", monitor_id },
            { "display", json::object() },
            { "nvidia", json::object() },
            { "vcp", json::object() }
        };
        const std::string transaction_id = "live-apply-owner";
        atomic_json(temp.path / L"apply_journal.json", {
            { "schema_version", 1 }, { "transaction_id", transaction_id }, { "monitor_id", monitor_id },
            { "owner_pid", GetCurrentProcessId() }, { "owner_creation", current_creation_time() }, { "status", "applying" },
            { "rollback", rollback }
        });

        ApplyEngine engine(hardware, temp.path);
        const Outcome rejected = engine.revert(transaction_id);
        check(rejected.ok && hardware.writes.empty(), "revert allows its own live process after the apply mutex is free");
        check(read_json(temp.path / L"apply_journal.json").value("status", std::string()) == "rolled_back",
              "same-process interrupted journal recovery is persisted");
    }
    {
        TempRoot temp;
        FakeHardware hardware;
        const std::string monitor_id = hardware.monitor["id"].get<std::string>();
        const json rollback = {
            { "monitor_id", monitor_id },
            { "display", json::object() },
            { "nvidia", json::object() },
            { "vcp", json::object() }
        };
        const std::string transaction_id = "foreign-live-owner";
        // PID 4 is the Windows System process; it is present but must never be
        // mistaken for a dead transaction owner when access to it is restricted.
        atomic_json(temp.path / L"apply_journal.json", {
            { "schema_version", 1 }, { "transaction_id", transaction_id }, { "monitor_id", monitor_id },
            { "owner_pid", 4 }, { "owner_creation", 0 }, { "status", "applying" },
            { "rollback", rollback }
        });

        ApplyEngine engine(hardware, temp.path);
        const Outcome rejected = engine.revert(transaction_id);
        check(!rejected.ok && hardware.writes.empty(), "revert refuses a journal owned by a different live process");
        check(read_json(temp.path / L"apply_journal.json").value("status", std::string()) == "applying",
              "foreign live-owner refusal leaves the journal untouched");
    }
    {
        TempRoot temp;
        FakeHardware hardware;
        save_mapping(temp.path, brightness_mapping(true));
        const std::string other_monitor = "DISPLAY#OTHER#WINGCONTROL";
        const json rollback = {
            { "monitor_id", other_monitor },
            { "display", json::object() },
            { "nvidia", json::object() },
            { "vcp", json{ { "brightness", json{ { "code", 0x10 }, { "value", 50 } } } } }
        };
        const std::string transaction_id = "disconnected-target";
        atomic_json(temp.path / L"apply_journal.json", {
            { "schema_version", 1 }, { "transaction_id", transaction_id }, { "monitor_id", other_monitor },
            { "owner_pid", 0x7fffffffu }, { "owner_creation", 0 }, { "status", "rolling_back" },
            { "rollback", rollback }
        });

        ApplyEngine engine(hardware, temp.path);
        const Outcome rejected = engine.revert(transaction_id);
        check(!rejected.ok, "revert refuses an abandoned snapshot for a disconnected monitor");
        check(hardware.writes.empty() && hardware.monitor["vcp"]["10"]["current"] == 50,
              "disconnected-target recovery sends no writes to the connected monitor");
    }
}

void test_apply_exception_triggers_rollback() {
    TempRoot temp;
    FakeHardware hardware;
    hardware.throw_vcp_after_write_value = 60;
    save_mapping(temp.path, brightness_mapping(true));
    ApplyEngine engine(hardware, temp.path);
    const ApplyResult result = engine.apply(brightness_profile());
    check(!result.ok, "exception thrown by a hardware setter is reported as an apply failure");
    check(hardware.monitor["vcp"]["10"]["current"] == 50, "exception after a hardware write still restores the baseline");
    check(read_json(temp.path / L"apply_journal.json").value("status", std::string()) == "rolled_back",
          "exception-driven rollback is persisted as complete");
}

void test_watchdog_waits_for_long_apply_mutex() {
    TempRoot temp;
    const fs::path journal_path = temp.path / L"apply_journal.json";
    atomic_json(journal_path, {
        { "schema_version", 1 }, { "transaction_id", "long-lock-test" }, { "owner_pid", GetCurrentProcessId() },
        { "owner_creation", 0 }, { "status", "applying" }, { "confirmation_deadline_ms", 0 },
        { "rollback", json::object() }
    });

    HANDLE held = CreateMutexW(nullptr, FALSE, kTestApplyMutexName);
    check(held != nullptr, "watchdog test creates named mutex");
    if (!held) return;
    const DWORD lock_result = WaitForSingleObject(held, 1000);
    check(lock_result == WAIT_OBJECT_0, "test owns apply mutex before launching watchdog");
    if (lock_result != WAIT_OBJECT_0) { CloseHandle(held); return; }

    std::atomic<int> watchdog_result{ -99 };
    std::thread watcher([&] { watchdog_result = ApplyEngine::watchdog(journal_path, GetCurrentProcessId(), "long-lock-test"); });
    std::this_thread::sleep_for(std::chrono::milliseconds(10500));
    check(watchdog_result.load() == -99, "watchdog survives a mutex wait longer than ten seconds while owner is alive");
    json journal = read_json(journal_path);
    journal["status"] = "committed";
    atomic_json(journal_path, journal);
    ReleaseMutex(held);
    CloseHandle(held);
    watcher.join();
    check(watchdog_result.load() == 0, "watchdog exits cleanly after its matching transaction commits");
}

} // namespace

int run_engine_tests() {
    failures = 0;
    run_group("snapshot_diff", test_diff);
    run_group("preflight_gates", test_preflight_gates);
    run_group("apply_and_confirm", test_apply_and_confirm);
    run_group("partial_write_rollback", test_apply_rollback_after_partial_write);
    run_group("dual_mode_reenumeration", test_dual_mode_reenumeration_gate);
    run_group("readback_mismatch_rollback", test_readback_mismatch_rolls_back);
    run_group("automatic_and_timeout", test_auto_and_timeout_rollback);
    run_group("resolved_mapping_bindings", test_validation_tracks_resolved_mappings);
    run_group("guided_mapping_confirmation", test_guided_mapping_confirmation_and_timeout);
    run_group("snapshot_capture_and_noop_restore", test_capture_and_noop_restore);
    run_group("abandoned_journal_recovery", test_revert_recovers_abandoned_journal);
    run_group("setter_exception_rollback", test_apply_exception_triggers_rollback);
    run_group("watchdog_long_mutex_wait", test_watchdog_waits_for_long_apply_mutex);
    return failures;
}
