#include <iostream>
#include <string>
#include <string_view>

#include "cairn/inspect.hpp"
#include "cairn/reader.hpp"

namespace {

constexpr std::string_view kVersion = "cairn-xbox 0.1.0-dev";

void print_help() {
    std::cout << kVersion << '\n'
              << "Experimental original Xbox emulator project.\n\n"
              << "Usage: cairn [--help | --version | --inspect <path>]\n"
              << "  --inspect <path>  Parse an .xbe, .xiso, or .iso file and print metadata.\n"
              << "The emulator core is not bootable yet.\n";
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
    std::cerr << "Unknown option: " << argv[1] << '\n';
    print_help();
    return 2;
}
