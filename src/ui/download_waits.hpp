#pragma once

#include "mega/download_limit.hpp"
#include "persistence/transfer_store.hpp"

#include <QByteArray>
#include <QHash>
#include <algorithm>
#include <limits>
#include <optional>

namespace mb2::desktop {

// An anonymous MEGA file, a folder child and a MegaCrypter data URL share
// storage. Only the metadata API is specific to the MegaCrypter provider.
// Changing slots or a proxy route must not reset a service wait.
struct DownloadScope {
    // Inside the existing protected queue credential only. Preserve the
    // original URL verbatim while the provider cannot supply a file name.
    static constexpr std::string_view unresolved = "mb2-crypter-pending:";
    QByteArray storage;
    QByteArray api;
    static DownloadScope from(std::string_view link);
};

class DownloadWaits {
public:
    using Wait = persistence::DownloadWait;

    void restore(const std::vector<Wait>& waits) {
        for (const auto& wait : waits) entries_.insert(QByteArray::fromStdString(wait.scope), wait);
    }

    const Wait* active(const DownloadScope& scope, qint64 now) const {
        const Wait* result = nullptr;
        for (const auto* key : {&scope.storage, &scope.api}) {
            if (key->isEmpty()) continue;
            const auto it = entries_.constFind(*key);
            if (it != entries_.cend() && it->untilMs > now && (!result || it->untilMs > result->untilMs))
                result = &it.value();
        }
        return result;
    }

    std::optional<Wait> report(const QByteArray& key, mega_service::DownloadLimit limit, qint64 now) {
        if (key.isEmpty() || !limit) return {};
        auto& wait = entries_[key];
        // Several workers may report the same incident. Count a new attempt
        // only after the previous wait expires.
        const bool overlap = wait.untilMs > now;
        const auto previous = wait.status == limit.status ? wait.attempts : 0u;
        const auto attempt = overlap && previous ? previous : std::min(previous + 1u, 3u);
        const auto until = now + 1000LL * limit.delay(attempt - 1);
        if (until <= wait.untilMs) return {};
        wait = {key.toStdString(), limit.status, until, attempt};
        return wait;
    }

    void succeeded(const DownloadScope& scope, qint64 now) {
        for (const auto* key : {&scope.storage, &scope.api}) {
            auto it = entries_.find(*key);
            if (it != entries_.end() && it->untilMs <= now) entries_.erase(it);
        }
    }

    int nextInterval(qint64 now) const {
        qint64 nearest = 0;
        for (const auto& entry : entries_) {
            if (entry.untilMs > now && (!nearest || entry.untilMs < nearest))
                nearest = entry.untilMs;
        }
        return static_cast<int>(std::clamp<qint64>(nearest - now, 0, std::numeric_limits<int>::max()));
    }

private:
    QHash<QByteArray, Wait> entries_;
};

} // namespace mb2::desktop
