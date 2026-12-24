#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>

#include "cairn/inspect.hpp"
#include "cairn/reader.hpp"
#include "cairn/runtime.hpp"

namespace {

constexpr std::string_view kVersion = "cairn-xbox 0.1.0-dev";

void print_help() {
    std::cout << kVersion << '\n'
              << "Experimental original Xbox emulator project.\n"
              << "Phase 2: XBE loader, 32-bit x86 interpreter, minimal HLE kernel.\n"
              << "Phase 3 foundation: 640x480 framebuffer renderer and Xbox gamepad input state.\n\n"
              << "Usage: cairn [--help | --version | --inspect <path> | --run <path> [--max-steps N]]\n"
              << "  --inspect <path>     Parse an .xbe, .xiso, or .iso file and print metadata.\n"
              << "  --run <path>         Load and run an .xbe (or default.xbe inside .xiso/.iso).\n"
              << "  --max-steps <N>      Instruction budget for --run (default "
              << cairn::kDefaultMaxSteps << ", hard cap " << cairn::kHardMaxSteps << ").\n";
}

std::string fileNameOf(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    if (slash == std::string::npos) {
        return path;
    }
    return path.substr(slash + 1);
}

int inspect_path(const std::string& path) {
    cairn::FileReader reader(path);
    if (!reader.isOpen()) {
        std::cerr << "Error: cannot open file: " << path << '\n';
        return 1;
    }
    const cairn::InspectionResult result = cairn::inspectGameFile(reader, fileNameOf(path));
    std::cout << cairn::toText(result);
    return result.ok ? 0 : 1;
}

int run_path(const std::string& path, std::uint64_t maxSteps) {
    cairn::FileReader reader(path);
    if (!reader.isOpen()) {
        std::cerr << "Error: cannot open file: " << path << '\n';
        return 1;
    }
    const cairn::RunResult result = cairn::runFromReader(reader, fileNameOf(path), maxSteps);
    std::cout << cairn::toText(result);
    return result.halted ? 0 : 1;
}

bool parseStepCount(const std::string& text, std::uint64_t& out) {
    if (text.empty()) {
        return false;
    }
    std::size_t consumed = 0;
    try {
        const unsigned long long value = std::stoull(text, &consumed, 10);
        if (consumed != text.size()) {
            return false;
        }
        out = static_cast<std::uint64_t>(value);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 1 || std::string_view(argv[1]) == "--help") {
        print_help();
        return 0;
    }
    if (std::string_view(argv[1]) == "--version") {
        std::cout << kVersion << '\n';
        return 0;
    }
    if (std::string_view(argv[1]) == "--inspect") {
        if (argc < 3) {
            std::cerr << "--inspect requires a file path\n";
            return 2;
        }
        return inspect_path(argv[2]);
    }
    if (std::string_view(argv[1]) == "--run") {
        if (argc < 3) {
            std::cerr << "--run requires a file path\n";
            return 2;
        }
        const std::string path = argv[2];
        std::uint64_t maxSteps = cairn::kDefaultMaxSteps;
        for (int i = 3; i < argc; ++i) {
            if (std::string_view(argv[i]) == "--max-steps") {
                if (i + 1 >= argc) {
                    std::cerr << "--max-steps requires a number\n";
                    return 2;
                }
                const std::string value = argv[++i];
                if (!parseStepCount(value, maxSteps)) {
                    std::cerr << "Invalid --max-steps value: " << value << '\n';
                    return 2;
                }
            } else {
                std::cerr << "Unknown option: " << argv[i] << '\n';
                print_help();
                return 2;
            }
        }
        return run_path(path, maxSteps);
    }
    std::cerr << "Unknown option: " << argv[1] << '\n';
    print_help();
    return 2;
}
