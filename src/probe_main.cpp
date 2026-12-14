#include "wing/engine.hpp"

#include <algorithm>
#include <charconv>
#include <cwctype>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct Options {
    bool help = false;
    wing::fs::path output;
    std::vector<int> codes;
    bool have_diff = false;
    wing::fs::path before;
    wing::fs::path after;
};

[[noreturn]] void usage_error(const std::string& message) {
    throw std::runtime_error(message + "\nUse --help para ver a sintaxe.");
}

std::vector<int> parse_codes(const std::wstring& input) {
    std::vector<int> codes;
    std::wstring token;
    auto consume = [&]() {
        if (token.empty()) return;
        if (token.size() >= 2 && token[0] == L'0' && (token[1] == L'x' || token[1] == L'X')) token.erase(0, 2);
        if (token.empty() || token.size() > 2) throw std::runtime_error("Cada codigo VCP deve ser hexadecimal de 1 ou 2 digitos");
        unsigned value = 0;
        const std::string digits = wing::narrow(token);
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() || value > 255)
            throw std::runtime_error("Codigo VCP hexadecimal invalido: " + digits);
        codes.push_back(static_cast<int>(value));
        token.clear();
    };
    for (wchar_t ch : input) {
        if (ch == L',' || ch == L';' || std::iswspace(ch)) consume();
        else token.push_back(ch);
    }
    consume();
    std::sort(codes.begin(), codes.end());
    codes.erase(std::unique(codes.begin(), codes.end()), codes.end());
    return codes;
}

Options parse_options(int argc, wchar_t** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::wstring argument = argv[index];
        if (argument == L"--help" || argument == L"-h") {
            options.help = true;
        } else if (argument == L"--output") {
            if (++index >= argc) usage_error("Falta o caminho depois de --output");
            options.output = argv[index];
        } else if (argument == L"--codes") {
            if (++index >= argc) usage_error("Falta a lista hexadecimal depois de --codes");
            options.codes = parse_codes(argv[index]);
        } else if (argument == L"--diff") {
            if (options.have_diff) usage_error("Use --diff apenas uma vez");
            if (index + 2 >= argc) usage_error("--diff exige os caminhos antes.json e depois.json");
            options.before = argv[++index];
            options.after = argv[++index];
            options.have_diff = true;
        } else {
            usage_error("Argumento desconhecido: " + wing::narrow(argument));
        }
    }
    return options;
}

void print_help() {
    std::cout <<
        "WingProbe - diagnostico somente leitura do WingControl\n\n"
        "Uso:\n"
        "  WingProbe [--output caminho.json] [--codes 10,12,14,60]\n"
        "  WingProbe --diff antes.json depois.json [--output diff.json]\n"
        "  WingProbe --help\n\n"
        "--codes adiciona codigos VCP hexadecimais explicitos; o probe nao varre codigos.\n"
        "O inventario nao abre interfaces USB nem envia relatorios.\n";
}

void write_result(const wing::json& value, const wing::fs::path& output) {
    const std::string serialized = value.dump(2) + "\n";
    if (output.empty()) {
        std::cout.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        if (!std::cout) throw std::runtime_error("Falha ao escrever JSON em stdout");
        return;
    }
    std::ofstream file(output, std::ios::binary | std::ios::trunc);
    if (!file) throw std::runtime_error("Nao foi possivel abrir o arquivo de saida: " + wing::narrow(output.wstring()));
    file.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
    file.flush();
    if (!file) throw std::runtime_error("Falha ao gravar JSON em: " + wing::narrow(output.wstring()));
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        const Options options = parse_options(argc, argv);
        if (options.help) {
            print_help();
            return 0;
        }
        if (options.have_diff) {
            const wing::json before = wing::read_json(options.before);
            const wing::json after = wing::read_json(options.after);
            write_result(wing::diff_snapshots(before, after), options.output);
            return 0;
        }
        wing::NativeHardware hardware;
        write_result(hardware.probe(options.codes), options.output);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WingProbe: " << error.what() << "\n";
        return 2;
    }
}
