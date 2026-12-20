#pragma once
#include "mega/upload_plan.hpp"
#include <functional>
#include <atomic>
#include <set>

namespace mb2::desktop::cleanup {
[[nodiscard]] bool eligible(const mega_service::UploadItem& item);
[[nodiscard]] std::string sourceVersion(const mega_service::UploadItem& item, core::StopToken stop = {});
// Own only the newly created local pieces until the complete batch is accepted.
// If a late check rejects the batch, retain any changed or replaced files.
using Keep = std::shared_ptr<std::atomic_bool>;
enum class Phase { waiting, hashing, cutting, written, checking, ready };
using Progress = std::function<void(const mega_service::UploadItem&, Phase, double)>;
using Ready = std::function<void(size_t, const mega_service::UploadItem&)>;
struct PendingParts;
using Pending = std::shared_ptr<PendingParts>;
[[nodiscard]] Pending prepare(mega_service::UploadPlan& plan, bool split, bool removeOriginal,
                              bool removeUploaded, core::StopToken stop, const Progress& progress = {}, const Keep& keep = {},
                              const Ready& ready = {}, const std::set<size_t>& delivered = {}, bool verifyParts = true);
void accept(const Pending& pending);
void discardCheckpoint(const std::filesystem::path& source, const std::string& version,
                       const std::vector<const mega_service::UploadItem*>& parts);
[[nodiscard]] bool removePublished(const mega_service::UploadItem& item, bool confirmed,
                                    core::StopToken stop);
}
