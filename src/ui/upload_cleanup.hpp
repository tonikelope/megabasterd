#pragma once
#include "mega/upload_plan.hpp"
#include <functional>
#include <atomic>

namespace mb2::desktop::cleanup {
[[nodiscard]] bool eligible(const mega_service::UploadItem& item);
[[nodiscard]] std::string sourceVersion(const mega_service::UploadItem& item, core::StopToken stop = {});
// Own only the newly created local pieces until the complete batch is accepted.
// If a late check rejects the batch, retain any changed or replaced files.
using Keep = std::shared_ptr<std::atomic_bool>;
enum class Phase { waiting, hashing, cutting, written, checking, ready };
using Progress = std::function<void(const mega_service::UploadItem&, Phase, double)>;
struct PendingParts;
using Pending = std::shared_ptr<PendingParts>;
[[nodiscard]] Pending prepare(mega_service::UploadPlan& plan, bool split, bool removeOriginal,
                              bool removeUploaded, core::StopToken stop, const Progress& progress = {}, const Keep& keep = {});
void accept(const Pending& pending);
[[nodiscard]] bool removePublished(const mega_service::UploadItem& item, bool confirmed,
                                    core::StopToken stop);
}
