#include <iostream>
#include <string_view>

namespace {

constexpr std::string_view kVersion = "cairn-xbox 0.1.0-dev";

void print_help() {
    std::cout << kVersion << '\n'
              << "Experimental original Xbox emulator project.\n\n"
              << "Usage: cairn [--help | --version]\n"
              << "The emulator core is not bootable yet.\n";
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
    std::cerr << "Unknown option: " << argv[1] << '\n';
    print_help();
    return 2;
}
