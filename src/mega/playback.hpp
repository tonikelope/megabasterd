#pragma once

#include "mega/mega_service.hpp"

namespace mb2::mega_service {

// One blocking source session on a worker, with the player driving every read.
// Returning false from read is terminal. Do not retain it outside the callback.
inline constexpr std::size_t playbackWindow = 1024 * 1024;
using PlaybackRead = std::function<bool(std::int64_t, std::span<std::byte>)>;
using Playback = std::function<bool(const FileResult&, const PlaybackRead&)>;

inline bool validPlaybackRead(std::int64_t size, std::int64_t offset, std::size_t count) {
    return offset >= 0 && offset < size && count > 0 && count <= playbackWindow &&
           static_cast<std::int64_t>(count) <= size - offset;
}

FileResult playPublicFile(std::string_view appKey, std::string_view link, core::StopToken stop,
                          const Playback& play, const PublicLinkGrant* account = nullptr,
                          core::Bandwidth bandwidth = {},
                          std::span<const smartproxy::CatalogEntry> routes = {},
                          SmartProxyOptions options = {});

} // namespace mb2::mega_service
