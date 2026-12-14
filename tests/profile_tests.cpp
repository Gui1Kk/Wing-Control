#include "wing/profiles.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace {
using namespace wing;

void expect(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

fs::path fresh_temp_dir() {
    wchar_t temp[MAX_PATH + 1]{};
    const DWORD length = GetTempPathW(MAX_PATH, temp);
    if (length == 0 || length >= MAX_PATH) throw std::runtime_error("GetTempPathW falhou");
    fs::path path(temp);
    path /= L"WingControl-profile-tests-" + widen(new_id());
    fs::create_directories(path);
    return path;
}

std::string read_bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Nao foi possivel ler arquivo de teste");
    std::ostringstream bytes;
    bytes << input.rdbuf();
    return bytes.str();
}

json profiles_envelope(const std::vector<Profile>& profiles) {
    json array = json::array();
    for (const auto& profile : profiles) array.push_back(profile);
    return json{{"schema_version", 1}, {"profiles", std::move(array)}};
}

void test_defaults_and_crud() {
    const fs::path root = fresh_temp_dir();
    try {
        ProfileStore store(root);
        store.load();
        expect(store.profiles().size() == 3, "a instalacao deve criar exatamente tres perfis");
        expect(store.profiles()[0].name == "HDR" && store.profiles()[1].name == "SDR" &&
               store.profiles()[2].name == "Competitivo", "nomes e ordem dos defaults incorretos");

        const auto& hdr = store.profiles()[0];
        const auto& sdr = store.profiles()[1];
        const auto& competitive = store.profiles()[2];
        expect(hdr.desired.at("display") == json{{"width",3840},{"height",2160},{"refresh_num",160},{"refresh_den",1},{"hdr",true}},
               "alvo de video HDR incorreto");
        expect(sdr.desired.at("display").at("hdr") == false, "HDR deve estar desligado em SDR");
        expect(competitive.desired.at("display") == json{{"width",1920},{"height",1080},{"refresh_num",320},{"refresh_den",1},{"hdr",false}},
               "alvo de video competitivo incorreto");
        expect(hdr.desired.at("nvidia").at("bpc") == 10 && sdr.desired.at("nvidia").at("bpc") == 10 &&
               competitive.desired.at("nvidia").at("bpc") == 8, "profundidade de cor dos defaults incorreta");
        expect(hdr.desired.at("monitor").at("hdr_mode") == "DisplayHDR" &&
               hdr.desired.at("monitor").at("local_dimming").is_null() &&
               sdr.desired.at("monitor").at("local_dimming") == "Off" &&
               competitive.desired.at("monitor").at("local_dimming") == "Off" &&
               competitive.desired.at("monitor").at("black_equalizer") == 50, "controles OSD dos defaults incorretos");
        expect(store.config().at("schema_version") == 1 && store.config().at("automation") == false &&
               store.config().at("rules").empty() && store.config().at("selected_monitor_id").is_null(),
               "configuracao inicial incorreta");
        expect(hdr.monitor_id.empty() && hdr.desired.at("icc").is_null(), "defaults nao devem associar monitor ou perfil ICC");

        Profile& added = store.add("Meu perfil", json{{"monitor", json::object()}, {"icc", nullptr}});
        const std::string added_id = added.id;
        Profile changed = added;
        changed.hotkey_mods = MOD_CONTROL | MOD_ALT;
        changed.hotkey_vk = 'K';
        changed.name = "Meu perfil editado";
        store.update(changed);
        const Profile& copy = store.duplicate(added_id);
        expect(copy.id != added_id && copy.name == "Meu perfil editado (copia)", "duplicacao nao gerou identidade e nome novos");
        expect(copy.hotkey_mods == 0 && copy.hotkey_vk == 0, "duplicacao deve limpar atalho");
        const std::string copy_id = copy.id;
        store.erase(added_id);
        expect(store.find(added_id) == nullptr && store.find(copy_id) != nullptr, "exclusao nao preservou o perfil duplicado");
        store.save();

        ProfileStore reloaded(root);
        reloaded.load();
        expect(reloaded.profiles().size() == 4 && reloaded.find(copy_id) != nullptr,
               "CRUD nao sobreviveu ao reload");
    } catch (...) {
        std::error_code ec;
        fs::remove_all(root, ec);
        throw;
    }
    std::error_code ec;
    fs::remove_all(root, ec);
}

void test_thousand_profile_roundtrip() {
    const fs::path root_a = fresh_temp_dir();
    const fs::path root_b = fresh_temp_dir();
    try {
        ProfileStore source(root_a);
        source.load();
        auto sample = default_profiles()[1].desired;
        std::vector<Profile> batch;
        batch.reserve(1000);
        for (int i = 0; i < 1000; ++i) {
            batch.push_back(Profile{new_id(), "Lote " + std::to_string(i), "", sample, 0, 0});
        }
        const fs::path import_path = root_a / L"batch.json";
        atomic_json(import_path, profiles_envelope(batch));
        source.import_file(import_path);
        expect(source.profiles().size() == 1003, "importacao de mil perfis alterou a contagem incorretamente");

        const fs::path export_path = root_a / L"all.json";
        source.export_file(export_path);
        ProfileStore restored(root_b);
        fs::create_directories(root_b);
        atomic_json(root_b / L"profiles.json", json{{"schema_version",1},{"profiles",json::array()}});
        atomic_json(root_b / L"config.json", json{{"schema_version",1},{"automation",false},{"rules",json::array()},{"selected_monitor_id",nullptr}});
        restored.load();
        restored.import_file(export_path);
        expect(restored.profiles().size() == 1003, "export/import de mil perfis nao preservou a contagem");
        expect(restored.profiles().front().name == "HDR" && restored.profiles().back().name == "Lote 999",
               "export/import nao preservou a ordem dos perfis");
    } catch (...) {
        std::error_code ec;
        fs::remove_all(root_a, ec);
        fs::remove_all(root_b, ec);
        throw;
    }
    std::error_code ec;
    fs::remove_all(root_a, ec);
    fs::remove_all(root_b, ec);
}

void test_invalid_import_is_transactional() {
    const fs::path root = fresh_temp_dir();
    try {
        ProfileStore store(root);
        store.load();
        const auto original_count = store.profiles().size();
        const auto original_profiles = read_bytes(root / L"profiles.json");
        const auto original_config = read_bytes(root / L"config.json");

        Profile invalid{new_id(), " \t\r\n", "", json::object(), 0, 0};
        const fs::path invalid_path = root / L"invalid.json";
        atomic_json(invalid_path, profiles_envelope({invalid}));
        bool rejected = false;
        try { store.import_file(invalid_path); } catch (...) { rejected = true; }
        expect(rejected, "importacao com nome vazio deveria ser rejeitada");
        expect(store.profiles().size() == original_count, "importacao invalida mudou o estado em memoria");
        expect(read_bytes(root / L"profiles.json") == original_profiles && read_bytes(root / L"config.json") == original_config,
               "importacao invalida alterou arquivos persistidos");

        Profile duplicate_a{new_id(), "A", "", json::object(), 0, 0};
        Profile duplicate_b = duplicate_a;
        duplicate_b.name = "B";
        atomic_json(invalid_path, profiles_envelope({duplicate_a, duplicate_b}));
        rejected = false;
        try { store.import_file(invalid_path); } catch (...) { rejected = true; }
        expect(rejected && store.profiles().size() == original_count, "IDs repetidos devem ser rejeitados sem alterar o store");
        expect(read_bytes(root / L"profiles.json") == original_profiles, "ID repetido alterou o arquivo de perfis");
    } catch (...) {
        std::error_code ec;
        fs::remove_all(root, ec);
        throw;
    }
    std::error_code ec;
    fs::remove_all(root, ec);
}

void test_corrupt_file_uses_backup() {
    const fs::path root = fresh_temp_dir();
    try {
        ProfileStore store(root);
        store.load();
        store.add("Existe somente no arquivo atual");
        expect(fs::exists(root / L"profiles.json.bak"), "gravar arquivo nao criou backup");
        {
            std::ofstream corrupt(root / L"profiles.json", std::ios::binary | std::ios::trunc);
            corrupt << "{ arquivo interrompido";
        }
        ProfileStore recovered(root);
        recovered.load();
        expect(recovered.profiles().size() == 3, "nao recuperou o snapshot valido de backup");
        expect(fs::exists(root / L"profiles.json.bak"), "recuperacao removeu o backup original");
    } catch (...) {
        std::error_code ec;
        fs::remove_all(root, ec);
        throw;
    }
    std::error_code ec;
    fs::remove_all(root, ec);
}

void test_rule_priority_and_path_matching() {
    const std::string first = "11111111-1111-4111-8111-111111111111";
    const std::string second = "22222222-2222-4222-8222-222222222222";
    const json rules = json::array({
        json{{"enabled", true}, {"profile_id", "not-a-uuid"}, {"executable", "C:/Games/alpha.exe"}},
        json{{"enabled", false}, {"profile_id", second}, {"executable", "C:/Games/alpha.exe"}},
        json{{"enabled", true}, {"profile_id", first}, {"executable", "C:/Games/./ALPHA.exe"}},
        json{{"enabled", true}, {"profile_id", second}, {"executables", json::array({"C:/Games/alpha.exe"})}}
    });
    expect(select_rule(rules, {"c:\\games\\alpha.exe"}) == first, "regra prioritaria ou comparacao de caminho case-insensitive falhou");
    expect(select_rule(rules, {"C:\\Games\\beta.exe"}).empty(), "regra fez match por basename ou caminho parcial");
    expect(select_rule(json::array({rules.back()}), {"C:\\Games\\alpha.exe"}) == second,
           "lista de executaveis nao foi aceita");
    expect(select_rule(json::object(), {"C:\\Games\\alpha.exe"}).empty(), "regras malformed devem ser ignoradas");
}

void test_deleting_profile_removes_its_rules() {
    const fs::path root = fresh_temp_dir();
    try {
        ProfileStore store(root);
        store.load();
        const std::string deleted_id = store.profiles().front().id;
        const std::string retained_id = store.profiles()[1].id;
        store.config()["rules"] = json::array({
            json{{"enabled", true}, {"profile_id", deleted_id}, {"executable", "C:/Games/first.exe"}},
            json{{"enabled", false}, {"profile_id", retained_id}, {"executable", "C:/Games/other.exe"}},
            json{{"enabled", true}, {"profile_id", deleted_id}, {"executable", "C:/Games/third.exe"}},
            json{{"enabled", true}, {"executable", "C:/Games/malformed.exe"}}
        });
        store.save();

        store.erase(deleted_id);

        expect(store.config().at("rules").size() == 2, "excluir perfil deve remover todas as regras que o referenciam");
        expect(store.config().at("rules")[0].at("profile_id") == retained_id,
               "excluir perfil deve manter regras de outros perfis");
        expect(!store.config().at("rules")[1].contains("profile_id"),
               "excluir perfil nao deve descartar regra malformed sem referencia ao perfil excluido");

        ProfileStore reloaded(root);
        reloaded.load();
        expect(reloaded.find(deleted_id) == nullptr && reloaded.config().at("rules").size() == 2,
               "exclusao e limpeza de regras devem sobreviver ao reload");
        expect(reloaded.config().at("rules")[0].at("profile_id") == retained_id,
               "config persistida nao preservou regra independente");
    } catch (...) {
        std::error_code ec;
        fs::remove_all(root, ec);
        throw;
    }
    std::error_code ec;
    fs::remove_all(root, ec);
}

void test_capture_only_readable_values() {
    const json monitor = {
        {"display", {{"width",3840},{"height",2160},{"refresh_num",160},{"refresh_den",1},{"hdr","unknown"}}},
        {"nvidia", {{"status","unsupported"},{"bpc",10},{"format","RGB"},{"range","Full"}}},
        {"vcp", {
            {"0x10", {{"readable",true},{"current",72},{"maximum",100}}},
            {"0x12", {{"readable",false},{"current",50},{"maximum",100}}}
        }},
        {"icc", json::array({"existing.icc"})}
    };
    const json captured = captured_settings(monitor);
    expect(captured.at("display").at("hdr").is_null(), "HDR desconhecido deve virar null");
    expect(!captured.contains("nvidia"), "NVIDIA nao suportada deve ser omitida");
    expect(captured.at("monitor").at("brightness") == 72 && !captured.at("monitor").contains("contrast"),
           "captura deve incluir somente brilho e contraste legiveis");
    expect(captured.at("icc").is_null(), "captura nao deve escolher ou alterar perfil ICC");

    json supported = monitor;
    supported["nvidia"] = {{"status","ok"},{"bpc",10},{"format","RGB"},{"range","Full"}};
    const json with_nvidia = captured_settings(supported);
    expect(with_nvidia.at("nvidia").at("bpc") == 10 && with_nvidia.at("nvidia").at("range") == "Full",
           "captura NVIDIA suportada nao copiou os valores legiveis");
}

void test_desired_schema_validation() {
    const Profile seed = default_profiles().front();
    auto rejected = [&](const json& desired) {
        Profile candidate = seed;
        candidate.desired = desired;
        try { validate_profile(candidate); }
        catch (...) { return true; }
        return false;
    };

    json desired = seed.desired;
    desired["unrecognized"] = true;
    expect(rejected(desired), "chave desconhecida de desired deveria falhar");
    desired = seed.desired;
    desired["display"]["depth"] = 10;
    expect(rejected(desired), "chave desconhecida de display deveria falhar");
    desired = seed.desired;
    desired["nvidia"]["bpc"] = 7;
    expect(rejected(desired), "BPC fora do conjunto suportado deveria falhar");
    desired = seed.desired;
    desired["monitor"]["brightness"] = 50.5;
    expect(rejected(desired), "controle numerico fracionario deveria falhar");
    desired = seed.desired;
    desired["monitor"]["unknown_control"] = "On";
    expect(rejected(desired), "controle OSD desconhecido deveria falhar");
    desired = seed.desired;
    desired["monitor"]["gamma"] = 2.2;
    expect(!rejected(desired), "gamma numerico documentado deveria ser aceito");
}
}

int run_profile_tests() {
    int failures = 0;
    const std::pair<const char*, void(*)()> tests[] = {
        {"defaults_and_crud", test_defaults_and_crud},
        {"thousand_profile_roundtrip", test_thousand_profile_roundtrip},
        {"invalid_import_is_transactional", test_invalid_import_is_transactional},
        {"corrupt_file_uses_backup", test_corrupt_file_uses_backup},
        {"rule_priority_and_path_matching", test_rule_priority_and_path_matching},
        {"deleting_profile_removes_its_rules", test_deleting_profile_removes_its_rules},
        {"capture_only_readable_values", test_capture_only_readable_values},
        {"desired_schema_validation", test_desired_schema_validation}
    };
    for (const auto& test : tests) {
        try {
            test.second();
            std::cout << "PASS profile " << test.first << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL profile " << test.first << ": " << error.what() << '\n';
        } catch (...) {
            ++failures;
            std::cerr << "FAIL profile " << test.first << ": erro desconhecido\n";
        }
    }
    return failures;
}
