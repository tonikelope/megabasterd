#include "mega/mega_service.hpp"

#include <array>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string_view>

namespace {

namespace service = mb2::mega_service;

int report(const service::FileResult &result) {
    switch (result.status) {
    case service::Status::success:
        std::cout << result.bytes << " bytes\n";
        return 0;
    case service::Status::invalidInput:
        std::cerr << "Invalid link or local configuration.\n";
        return 2;
    case service::Status::unsafeDestination:
        std::cerr << "Choose a new file in an existing destination directory.\n";
        return 2;
    case service::Status::temporaryUnavailable:
        std::cerr << "The temporary download folder is unavailable.\n";
        return 2;
    case service::Status::routeCooling:
        std::cerr << "SmartProxy routes are temporarily cooling down.\n";
        return 2;
    case service::Status::routeUnavailable:
        std::cerr << "No eligible SmartProxy route is available.\n";
        return 2;
    case service::Status::timedOut:
        std::cerr << "The operation timed out.\n";
        return 1;
    case service::Status::cancelled:
        std::cerr << "The operation was cancelled.\n";
        return 1;
    case service::Status::sdkError:
        std::cerr << "MEGA SDK error " << result.sdkError << '\n';
        return 1;
    }
    return 1;
}

template <typename Char> int run(int argc, Char **argv) {
    if (argc < 2) {
        std::cerr << "Usage: mb2-mega-probe inspect | download <destination-file>\n"
                     "Provide the authorized public file link on standard input.\n";
        return 2;
    }
    const auto command = std::filesystem::path(argv[1]);
    const auto inspect = command == "inspect" && argc == 2;
    const auto download = command == "download" && argc == 3;
    if (!inspect && !download) {
        std::cerr << "Expected inspect or download <destination-file>.\n";
        return 2;
    }

    const auto appKey = service::applicationKeyFromEnvironment();
    std::array<char, 4098> buffer{};
    if (!std::cin.getline(buffer.data(), static_cast<std::streamsize>(buffer.size()))) {
        std::cerr << "Provide one public file link on standard input.\n";
        return 2;
    }
    auto length = static_cast<std::size_t>(std::cin.gcount());
    if (!std::cin.eof()) {
        --length;
    }
    auto link = std::string_view(buffer.data(), length);
    if (link.ends_with('\r')) {
        link.remove_suffix(1);
    }

    return report(inspect
                      ? service::inspectPublicFile(appKey, link)
                      : service::downloadPublicFile(appKey, link, std::filesystem::path(argv[2])));
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
#else
int main(int argc, char **argv)
#endif
{
    try {
        return run(argc, argv);
    } catch (const std::exception &) {
        std::cerr << "Could not complete the local operation.\n";
        return 1;
    }
}
