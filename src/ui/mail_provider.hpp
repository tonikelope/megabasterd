#pragma once

#include <QString>
#include <array>

namespace mb2::desktop::mail {

// Stable provider IDs can be saved in settings. Endpoints are never taken from
// imported settings, mailbox addresses or messages.
struct Provider {
    const char* id;
    const char* name;
    const char* website;
    const char* api;
};
inline constexpr Provider mailTm{"mail.tm", "Mail.tm", "https://mail.tm/", "https://api.mail.tm"};
inline constexpr std::array providers{mailTm};

inline int indexOf(const QString& id)
{
    for (int i = 0; i < static_cast<int>(providers.size()); ++i)
        if (id == QLatin1StringView(providers[i].id)) return i;
    return -1;
}

} // namespace mb2::desktop::mail
