#include "platform/credential_store.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <random>
#include <string>
#include <utility>

namespace credentials = mb2::platform;

namespace {

using credentials::CredentialId;
using credentials::CredentialKind;
using credentials::CredentialStatus;

constexpr std::array first{std::byte{0x42}, std::byte{0}, std::byte{0xfe}};
constexpr std::array second{std::byte{0x37}, std::byte{0x6}, std::byte{0}, std::byte{0xaa}};

bool inputsStayOutsideVault() {
    constexpr CredentialId invalid{CredentialKind::megaSession, "wrong-format"};
    constexpr auto goodId = "0123456789abcdef0123456789abcdef";
    constexpr CredentialId valid{CredentialKind::megaSession, goodId};
    constexpr CredentialId invalidKind{static_cast<CredentialKind>(99), goodId};
    constexpr std::array<std::byte, credentials::maxCredentialBytes + 1> tooLarge{};

    const auto read = credentials::readCredential(invalid);
    if (read.status != CredentialStatus::invalidInput || !read.secret.bytes().empty() ||
        credentials::eraseCredential(invalidKind) != CredentialStatus::invalidInput ||
        credentials::writeCredential(invalid, first) != CredentialStatus::invalidInput ||
        credentials::writeCredential(valid, {}) != CredentialStatus::invalidInput ||
        credentials::writeCredential(valid, tooLarge) != CredentialStatus::invalidInput) {
        return false;
    }

    credentials::Secret secret(first);
    credentials::Secret moved(second);
    moved = std::move(secret);
    return std::ranges::equal(moved.bytes(), first);
}

bool canSkip(CredentialStatus status) {
    return status == CredentialStatus::unavailable || status == CredentialStatus::locked ||
           status == CredentialStatus::accessDenied;
}

class TestEntry {
  public:
    explicit TestEntry(CredentialId id) : id_(id) {}

    ~TestEntry() {
        if (written_ && !erase()) {
            std::cerr << "Could not remove a synthetic credential from the system vault.\n";
        }
    }

    bool write(std::span<const std::byte> value) {
        if (credentials::writeCredential(id_, value) != CredentialStatus::success) {
            return false;
        }
        written_ = true;
        return true;
    }

    bool matches(std::span<const std::byte> value) const {
        auto result = credentials::readCredential(id_);
        return result.status == CredentialStatus::success &&
               std::ranges::equal(result.secret.bytes(), value);
    }

    bool erase() {
        const auto status = credentials::eraseCredential(id_);
        if (status == CredentialStatus::success || status == CredentialStatus::notFound) {
            written_ = false;
            return credentials::readCredential(id_).status == CredentialStatus::notFound;
        }
        return false;
    }

  private:
    CredentialId id_;
    bool written_ = false;
};

int exerciseVault() {
    constexpr auto hexadecimal = "0123456789abcdef";
    std::random_device random;
    std::uniform_int_distribution<unsigned> digit(0, 15);
    std::string uniqueId(32, '0');
    std::ranges::generate(uniqueId, [&] { return hexadecimal[digit(random)]; });

    const CredentialId sessionId{CredentialKind::megaSession, uniqueId};
    const CredentialId proxyId{CredentialKind::proxyCredential, uniqueId};
    const auto sessionState = credentials::readCredential(sessionId).status;
    const auto proxyState = credentials::readCredential(proxyId).status;
    if (canSkip(sessionState) || canSkip(proxyState)) {
        std::cout << "Native credential vault unavailable, locked, or inaccessible.\n";
        return 77;
    }
    if (sessionState != CredentialStatus::notFound || proxyState != CredentialStatus::notFound) {
        std::cerr << "The synthetic credential identifiers are already occupied.\n";
        return 1;
    }

    TestEntry session(sessionId);
    TestEntry proxy(proxyId);
    if (!session.write(first) || !proxy.write(second) || !session.matches(first) ||
        !proxy.matches(second) || !session.write(second) || !session.matches(second) ||
        !proxy.matches(second)) {
        std::cerr << "Synthetic credential storage or replacement failed.\n";
        return 1;
    }

    const bool removedSession = session.erase();
    const bool removedProxy = proxy.erase();
    if (!removedSession || !removedProxy) {
        std::cerr << "Synthetic credential removal could not be verified.\n";
        return 1;
    }
    std::cout << "Native vault create, read, overwrite, isolation and erase passed.\n";
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    if (!inputsStayOutsideVault()) {
        std::cerr << "Credential boundary contract failed.\n";
        return 1;
    }
    if (argc == 1) {
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--native") {
        return exerciseVault();
    }
    std::cerr << "Usage: mb2_credential_smoke [--native]\n";
    return 2;
}
