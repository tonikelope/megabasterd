#include "mega/upload_plan.hpp"
#include <sodium.h>
#include <mega/localpath.h>
#include "mega/import_source.hpp"
#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <set>
#include <map>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <io.h>
#include <cstring>
#include "mega/sdk_path.hpp"
#else
#include <unistd.h>
#endif
#include <fcntl.h>
#include <sys/stat.h>

namespace mb2::mega_service {
namespace fs = std::filesystem;

std::string UploadPart::suffix() const {
    return count == 1 ? std::string{} : ".part" + std::to_string(index) + "-" + std::to_string(count);
}

bool validUploadName(std::string_view name) {
    if (name.empty() || name.ends_with('.') || name.ends_with(' ') ||
        name.find_first_of("<>:\"/\\|?*") != std::string_view::npos ||
        std::ranges::any_of(name, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; })) {
        return false;
    }
    auto stem = std::string(name.substr(0, name.find('.')));
    for (auto &ch : stem) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    const auto deviceNumber = std::string_view(stem).substr(std::min<std::size_t>(3, stem.size()));
    const auto numberedDevice =
        (stem.starts_with("com") || stem.starts_with("lpt")) &&
        ((deviceNumber.size() == 1 && deviceNumber[0] >= '1' && deviceNumber[0] <= '9') ||
         deviceNumber == "\xc2\xb9" || deviceNumber == "\xc2\xb2" || deviceNumber == "\xc2\xb3");
    return !numberedDevice && stem != "con" && stem != "prn" && stem != "aux" && stem != "nul" &&
           stem != "conin$" && stem != "conout$" && stem != "clock$";
}

bool validUploadDirectory(std::string_view directory) {
    if (directory.empty()) return true;
    if (directory.size() > 4096 || directory.ends_with('/')) return false;
    for (unsigned depth = 1; depth <= 256; ++depth) {
        const auto end = directory.find('/');
        if (!validUploadName(directory.substr(0, end))) return false;
        if (end == std::string_view::npos) return true;
        directory.remove_prefix(end + 1);
    }
    return false;
}

std::string_view relativeUploadPath(std::string_view path) {
    if (path.starts_with('/')) path.remove_prefix(1);
    if (path.ends_with('/')) path.remove_suffix(1);
    return path;
}

std::string canonicalUploadName(std::string name) {
    if (std::ranges::any_of(name, [](unsigned char ch) { return ch >= 0x80; }))
        mega::LocalPath::utf8_normalize(&name);
    return name;
}

std::string uploadBaseName(const fs::path& path) {
    const auto name = path.filename().u8string();
    return canonicalUploadName({reinterpret_cast<const char*>(name.data()), name.size()});
}

bool distinctUploadNames(const std::vector<UploadTreeEntry>& tree, core::StopToken stop) {
    // Parent paths remain local keys. Two equivalent sibling directories
    // are themselves a collision, irrespective of their children.
    std::set<std::pair<fs::path, std::string>> names;
    for (const auto& entry : tree) {
        if (stop.stop_requested()) return false;
        if (entry.relative.empty()) continue;
        auto name = uploadBaseName(entry.relative);
        if (!validUploadName(name) ||
            !names.emplace(entry.relative.parent_path(), std::move(name)).second) return false;
    }
    return true;
}

bool validUploadPath(std::string_view path) {
    return path.find("//") == std::string_view::npos && validUploadDirectory(relativeUploadPath(path));
}

namespace {
constexpr auto limit = uploadEntryLimit;
bool safeEntry(const fs::path& path, bool& directory) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || (!fs::is_regular_file(status) && !fs::is_directory(status))) return false;
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
    directory = fs::is_directory(status);
    return validUploadName(uploadBaseName(path));
}

bool measure(const fs::path& path, UploadPart& part) {
    std::error_code ec;
    const auto n = fs::file_size(path, ec);
    if (ec || n > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max())) return false;
    part.modified = fs::last_write_time(path, ec);
    part.sourceBytes = part.bytes = static_cast<std::int64_t>(n);
    return !ec;
}

void sortBranches(std::vector<UploadBranch>& groups) {
    std::ranges::sort(groups, [](const auto& a, const auto& b) {
        return a.bytes != b.bytes ? a.bytes > b.bytes :
            !a.entries.empty() && !b.entries.empty() && a.entries.front().relative < b.entries.front().relative;
    });
}

PlanError scanTree(const fs::path& root, std::vector<UploadBranch>& groups,
                   UploadSelection& result, core::StopToken stop, const ScanProgress& progress) {
    std::error_code ec;
    fs::recursive_directory_iterator cursor(root, fs::directory_options::none, ec), end;
    if (ec) return PlanError::unreadable;
    ++result.folders;
    groups.emplace_back();
    while (cursor != end) {
        if (stop.stop_requested()) return PlanError::cancelled;
        if (cursor.depth() >= 256) return PlanError::tooMany;
        const auto& path = cursor->path();
        bool dir = false;
        // Use the iterator's cached metadata where available. Never descend
        // through a link or a Windows reparse point.
#ifdef _WIN32
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return PlanError::unreadable;
#endif
        const auto status = cursor->symlink_status(ec);
        dir = fs::is_directory(status);
        if (ec || (!dir && !fs::is_regular_file(status)) || !validUploadName(uploadBaseName(path)))
            return PlanError::unreadable;
        if (cursor.depth() == 0 && !groups.back().entries.empty()) groups.emplace_back();
        auto& branch = groups.back();
        auto& entry = branch.entries.emplace_back(UploadTreeEntry{path.lexically_relative(root), dir});
        if (dir) ++result.folders;
        else {
            const auto bytes = cursor->file_size(ec);
            if (ec || bytes > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max() - result.bytes))
                return PlanError::unreadable;
            entry.part.modified = cursor->last_write_time(ec);
            if (ec) return PlanError::unreadable;
            entry.part.sourceBytes = entry.part.bytes = static_cast<std::int64_t>(bytes);
            branch.bytes += entry.part.bytes;
            result.bytes += entry.part.bytes;
            ++result.files;
        }
        if (progress && (result.files + result.folders) % 512 == 0)
            progress(result.files, result.folders, result.bytes);
        cursor.increment(ec);
        if (ec) return PlanError::unreadable;
    }
    sortBranches(groups);
    return PlanError::none;
}
} // namespace

bool walkUploadTree(const fs::path& source, const std::vector<UploadTreeEntry>& tree,
                    std::uint64_t destination, core::StopToken stop,
                    const std::function<std::optional<std::uint64_t>(const UploadTreeEntry&, std::uint64_t)>& visit) {
    if (tree.empty() || !tree.front().relative.empty() || !tree.front().directory ||
        !distinctUploadNames(tree, stop)) return false;
    std::map<fs::path, std::uint64_t> parents;
    for (const auto& entry : tree) {
        if (stop.stop_requested()) return false;
        const auto& relative = entry.relative;
        const auto local = relative.empty() ? source : source / relative;
        bool dir = false;
        if (relative.has_root_path() || !safeEntry(local, dir) || dir != entry.directory) return false;
        auto parent = destination;
        if (!relative.empty()) {
            const auto found = parents.find(relative.parent_path());
            if (found == parents.end()) return false;
            parent = found->second;
        }
        // Never follow a folder replaced with a link after planning.
        for (auto path = local; path != source; ) {
            path = path.parent_path();
            if (path.empty() || !safeEntry(path, dir) || !dir) return false;
        }
        if (!entry.directory) {
            UploadPart current;
            if (!measure(local, current) || current.bytes != entry.part.bytes ||
                current.modified != entry.part.modified) return false;
        }
        const auto handle = visit(entry, parent);
        if (!handle) return false;
        if (entry.directory && !parents.emplace(relative, *handle).second) return false;
    }
    return true;
}

bool uploadSelectionUnchanged(const UploadItem& item, core::StopToken stop) {
    if (item.remote) return false; // Requires a new grant and a matching remote tree.
    if (stop.stop_requested()) return false;
    if (!item.tree.empty()) {
        // Validate every member before starting a recovered tree. Remote folders are created only after this pass.
        return walkUploadTree(item.source, item.tree, 1, stop,
            [](const UploadTreeEntry&, std::uint64_t) { return std::optional<std::uint64_t>{1}; });
    }
    bool directory = false;
    UploadPart current;
    return safeEntry(item.source, directory) && !directory && measure(item.source, current) &&
           current.sourceBytes == item.part.sourceBytes && current.modified == item.part.modified;
}

UploadSelection inspectUploads(const std::vector<fs::path>& files, core::StopToken stop, const ScanProgress& progress) {
    if (files.empty()) return {PlanError::unreadable};
    UploadSelection result;
    std::set<fs::path> unique;
    for (auto file : files) {
        if (stop.stop_requested()) return {PlanError::cancelled};
        if (!file.is_absolute()) return {PlanError::unreadable};
        file = file.lexically_normal();
        if (file.filename().empty()) file = file.parent_path();
        if (!unique.insert(file).second) continue;
        bool directory = false;
        if (!safeEntry(file, directory)) return {PlanError::unreadable};
        auto& source = result.sources.emplace_back(UploadSelection::Source{file});
        if (directory) {
            const auto before = result.bytes;
            const auto error = scanTree(file, source.branches, result, stop, progress);
            if (error != PlanError::none) return {error};
            source.part.bytes = result.bytes - before;
            continue;
        } else {
            if (!measure(file, source.part)) return {PlanError::unreadable};
            ++result.files;
        }
        if (source.part.bytes > std::numeric_limits<std::int64_t>::max() - result.bytes)
            return {PlanError::unreadable};
        result.bytes += source.part.bytes;
    }
    return result;
}

bool UploadSelection::validRoot() const {
    return remoteRoot.empty() || (sources.size() == 1 && !sources.front().branches.empty() &&
           !sources.front().remote && validUploadRoot(remoteRoot));
}

UploadSelection filterUploads(const UploadSelection& inspected, const std::vector<bool>& keep, core::StopToken stop) {
    if (inspected.error != PlanError::none) return {inspected.error};
    if (!inspected.validRoot() || keep.empty() || keep.size() != inspected.folders + inspected.files)
        return {PlanError::unreadable};
    UploadSelection result;
    result.remoteRoot = inspected.remoteRoot;
    std::size_t next = 0;
    for (const auto& original : inspected.sources) {
        if (stop.stop_requested()) return {PlanError::cancelled};
        if (original.remote || next >= keep.size()) return {PlanError::unreadable};
        const bool include = keep[next++];
        if (!include) {
            for (const auto& branch : original.branches) {
                for (std::size_t i = 0; i < branch.entries.size(); ++i)
                    if (next >= keep.size() || keep[next++]) return {PlanError::unreadable};
            }
            continue;
        }
        auto& source = result.sources.emplace_back(UploadSelection::Source{original.path});
        if (original.branches.empty()) {
            source.part = original.part;
            ++result.files;
        } else {
            ++result.folders;
            for (const auto& branch : original.branches) {
                UploadBranch chosen;
                std::set<fs::path> parents;
                for (const auto& entry : branch.entries) {
                    if (stop.stop_requested()) return {PlanError::cancelled};
                    if (next >= keep.size()) return {PlanError::unreadable};
                    if (!keep[next++]) continue;
                    const auto parent = entry.relative.parent_path();
                    if (entry.relative.empty() || (parent.empty() ? !chosen.entries.empty() : !parents.contains(parent)))
                        return {PlanError::unreadable};
                    if (entry.directory) {
                        if (!parents.insert(entry.relative).second) return {PlanError::unreadable};
                        ++result.folders;
                    } else {
                        if (entry.part.bytes < 0 || entry.part.bytes > branch.bytes - chosen.bytes)
                            return {PlanError::unreadable};
                        chosen.bytes += entry.part.bytes;
                        ++result.files;
                    }
                    chosen.entries.push_back(entry);
                }
                if (chosen.entries.empty()) continue;
                if (chosen.bytes > original.part.bytes - source.part.bytes) return {PlanError::unreadable};
                source.part.bytes += chosen.bytes;
                source.branches.push_back(std::move(chosen));
            }
            // An empty directory still has a branch. An empty branch list denotes a file.
            if (source.branches.empty()) source.branches.emplace_back();
            else sortBranches(source.branches);
        }
        if (source.part.bytes < 0 || source.part.bytes > inspected.bytes - result.bytes)
            return {PlanError::unreadable};
        result.bytes += source.part.bytes;
    }
    if (next != keep.size() || result.sources.empty()) return {PlanError::unreadable};
    return result;
}

UploadPlan prepareUploads(UploadSelection selection, bool splitFolder, core::StopToken stop,
                          std::string_view remotePath) {
    if (selection.error != PlanError::none) return {selection.error};
    if (selection.sources.empty() || !selection.validRoot() || !validUploadPath(remotePath)) return {PlanError::unreadable};
    const auto prefix = canonicalUploadName(std::string(relativeUploadPath(remotePath)));
    if (!selection.remoteRoot.empty()) {
        selection.remoteRoot = canonicalUploadName(std::move(selection.remoteRoot));
        if (selection.remoteRoot.empty() || !validUploadRoot(selection.remoteRoot)) return {PlanError::unreadable};
    }
    if ((!relativeUploadPath(remotePath).empty() && prefix.empty()) || !validUploadDirectory(prefix))
        return {PlanError::unreadable};
    UploadPlan result{PlanError::none};
    if (selection.sources.size() > limit) return {PlanError::tooMany};
    result.items.reserve(selection.sources.size());
    std::set<std::pair<std::string, std::string>> names;
    std::size_t count = 0;
    for (auto& source : selection.sources) {
        if (stop.stop_requested()) return {PlanError::cancelled};
        const auto& file = source.path;
        if (source.remote) {
            const auto& info = source.remote->info;
            if (splitFolder || !file.empty() || !source.branches.empty() || !validUploadName(info.name) ||
                info.bytes < 0 || info.bytes != source.part.bytes || ++count > limit) return {PlanError::unreadable};
            if (!names.emplace(prefix, canonicalUploadName(info.name)).second) return {PlanError::conflict};
            result.items.push_back({{}, source.part, 0, {}, prefix, {}, std::move(source.remote)});
            continue;
        }
        // MegaDoctor submits each first-level child as its own upload, even for one account.
        // Rebase the already inspected manifest. Never walk the directory again here.
        if (splitFolder && !source.branches.empty() && !source.branches.front().entries.empty()) {
            auto directory = prefix;
            if (!selection.remoteRoot.empty()) {
                if (!directory.empty()) directory += '/';
                directory += selection.remoteRoot;
            } else if (directory.empty()) directory = uploadBaseName(file);
            if (!validUploadDirectory(directory)) return {PlanError::unreadable};
            for (auto& branch : source.branches) {
                if (stop.stop_requested()) return {PlanError::cancelled};
                if (branch.entries.empty()) return {PlanError::unreadable};
                if (++count > limit) return {PlanError::tooMany};
                const auto& first = branch.entries.front();
                const auto top = first.relative;
                if (top.empty() || top == "." || top == ".." || top != top.filename()) return {PlanError::unreadable};
                if (!names.emplace(directory, uploadBaseName(top)).second) return {PlanError::conflict};
                if (!first.directory) {
                    if (branch.entries.size() != 1 || first.part.bytes != branch.bytes)
                        return {PlanError::unreadable};
                    result.items.push_back({file / top, first.part, 0, {}, directory});
                    continue;
                }
                branch.entries.front().relative.clear();
                for (std::size_t n = 1; n < branch.entries.size(); ++n) {
                    auto& path = branch.entries[n].relative;
                    if (path.empty() || *path.begin() != top) return {PlanError::unreadable};
                    path = path.lexically_relative(top);
                    if (path.empty() || path == "." || path.is_absolute() ||
                        std::ranges::find(path, fs::path("..")) != path.end()) return {PlanError::unreadable};
                }
                result.items.push_back({file / top, {branch.bytes, 0, branch.bytes}, 0, std::move(branch.entries), directory});
            }
            continue;
        }
        if (++count > limit) return {PlanError::tooMany};
        if (!names.emplace(prefix, selection.remoteRoot.empty() ? uploadBaseName(file) : selection.remoteRoot).second)
            return {PlanError::conflict};
        auto& item = result.items.emplace_back(UploadItem{file, source.part, 0, {}, prefix});
        item.remoteRoot = selection.remoteRoot;
        if (!source.branches.empty()) {
            item.part.sourceBytes = item.part.bytes;
            std::size_t members = 1;
            for (const auto& branch : source.branches) members += branch.entries.size();
            item.tree.reserve(members);
            item.tree.push_back({{}, true});
            for (auto& branch : source.branches) {
                if (stop.stop_requested()) return {PlanError::cancelled};
                for (auto& entry : branch.entries) item.tree.push_back(std::move(entry));
            }
        }
    }
    for (const auto& item : result.items) {
        if (!item.tree.empty() && !distinctUploadNames(item.tree, stop))
            return {stop.stop_requested() ? PlanError::cancelled : PlanError::conflict};
    }
    return result;
}

UploadPlan splitUploadFolders(UploadPlan plan, std::int64_t maxBytes, core::StopToken stop) {
    if (plan.error != PlanError::none) return plan;
    if (maxBytes < 0 || plan.items.size() > limit) return {PlanError::tooMany};
    // A work stack keeps the traversal bounded even for deeply nested trees.
    std::ranges::reverse(plan.items);
    UploadPlan result{PlanError::none};
    while (!plan.items.empty()) {
        if (stop.stop_requested()) return {PlanError::cancelled};
        auto item = std::move(plan.items.back());
        plan.items.pop_back();
        if (item.tree.empty() || item.part.bytes <= maxBytes) {
            result.items.push_back(std::move(item));
            continue;
        }
        if (item.tree.size() < 2 || !item.tree.front().directory || !item.tree.front().relative.empty())
            return {PlanError::unreadable};
        auto directory = item.remoteDirectory;
        if (!directory.empty()) directory += '/';
        directory += item.remoteRoot.empty() ? uploadBaseName(item.source) : item.remoteRoot;
        if (!validUploadDirectory(directory)) return {PlanError::unreadable};
        UploadSelection selection;
        auto& source = selection.sources.emplace_back();
        source.path = std::move(item.source);
        source.part = item.part;
        std::map<fs::path, std::size_t> branches;
        auto remaining = item.part.bytes;
        for (std::size_t i = 1; i < item.tree.size(); ++i) {
            auto& entry = item.tree[i];
            if (stop.stop_requested()) return {PlanError::cancelled};
            if (entry.relative.empty() || entry.relative.is_absolute()) return {PlanError::unreadable};
            const auto top = *entry.relative.begin();
            const auto [pos, created] = branches.emplace(top, source.branches.size());
            if (created) source.branches.emplace_back();
            auto& branch = source.branches[pos->second];
            if (!entry.directory) {
                if (entry.part.bytes < 0 || entry.part.bytes > remaining) return {PlanError::unreadable};
                remaining -= entry.part.bytes;
                branch.bytes += entry.part.bytes;
            }
            branch.entries.push_back(std::move(entry));
        }
        if (remaining) return {PlanError::unreadable};
        sortBranches(source.branches);
        auto children = prepareUploads(std::move(selection), true, stop, directory);
        if (children.error != PlanError::none) return children;
        if (result.items.size() + plan.items.size() + children.items.size() > limit)
            return {PlanError::tooMany};
        for (auto it = children.items.rbegin(); it != children.items.rend(); ++it)
            plan.items.push_back(std::move(*it));
    }
    return result;
}

FileReader openUploadSource(const fs::path &path) {
    FileReader source;
#ifdef _WIN32
    const auto native = windowsPath(path);
    const auto file = CreateFileW(native.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return source;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(file);
        return source;
    }
    const int descriptor =
        _open_osfhandle(reinterpret_cast<std::intptr_t>(file), _O_RDONLY | _O_BINARY);
    if (descriptor == -1) {
        CloseHandle(file);
        return source;
    }
    source.reset(_fdopen(descriptor, "rb"));
    if (!source) {
        _close(descriptor);
    }
#else
    const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor == -1) {
        return source;
    }
    struct stat info{};
    if (fstat(descriptor, &info) == 0 && S_ISREG(info.st_mode)) {
        source.reset(fdopen(descriptor, "rb"));
    }
    if (!source) {
        close(descriptor);
    }
#endif
    return source;
}

#ifdef _WIN32
// Bind a checkpoint to the locked file, not just its name, size and mtime.
// A new USN or file identity invalidates it even if the timestamp was restored.
static bool sourceVersion(std::FILE* source, UploadDigest& digest) {
    auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(source)));
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    alignas(USN_RECORD_V2) unsigned char data[1024]{};
    DWORD bytes{};
    if (!GetFileInformationByHandle(handle, &info) ||
        !GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic)) ||
        !DeviceIoControl(handle, FSCTL_READ_FILE_USN_DATA, nullptr, 0, data, sizeof(data), &bytes, nullptr) ||
        bytes < offsetof(USN_RECORD_V2, FileName)) return false;
    USN_RECORD_V2 record{};
    std::memcpy(&record, data, std::min<std::size_t>(bytes, sizeof(record)));
    const auto id = (std::uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow;
    if (record.MajorVersion != 2 || record.Usn <= 0 || !id || record.FileReferenceNumber != id) return false;
    const std::uint64_t version[] = {info.dwVolumeSerialNumber, id, static_cast<std::uint64_t>(record.Usn),
        static_cast<std::uint64_t>(basic.CreationTime.QuadPart), static_cast<std::uint64_t>(basic.ChangeTime.QuadPart),
        static_cast<std::uint64_t>(basic.LastWriteTime.QuadPart), info.nFileSizeHigh, info.nFileSizeLow};
    crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(version), sizeof(version));
    return true;
}
#endif

CopyStatus prepareUploadSource(std::FILE* source, const fs::path& original, const fs::path& snapshot,
                               std::int64_t offset, std::int64_t total, core::StopToken stop,
                               std::chrono::steady_clock::time_point deadline, const UploadCheckpoints& storage,
                               UploadCheckpointKey& scope, fs::path& input) {
    if (!source || offset < 0 || scope.size < 0 || total < scope.size || offset > total - scope.size)
        return CopyStatus::readError;
    if (stop.stop_requested() || std::chrono::steady_clock::now() >= deadline) return CopyStatus::stopped;
    scope.nativeVersion = false;
#ifdef _WIN32
    if (!offset && scope.size == total) {
        input = original;
        if (!storage.save || !total) return CopyStatus::success;
        if ((!storage.hasContentDigest || !storage.hasContentDigest()) && sourceVersion(source, scope.digest)) {
            scope.nativeVersion = true;
            return CopyStatus::success;
        }
        // Older checkpoints and volumes without a change journal still use
        // the content digest. Hash in place without writing another file.
        return copyUploadRange(source, {}, 0, total, stop, deadline, &scope.digest);
    }
#else
    (void)original;
#endif
    input = snapshot;
    return copyUploadRange(source, snapshot, offset, scope.size, stop, deadline, storage.save ? &scope.digest : nullptr);
}

CopyStatus copyUploadRange(std::FILE* source, const fs::path& destination, std::int64_t offset,
                           std::int64_t bytes, core::StopToken stop,
                           std::chrono::steady_clock::time_point deadline, UploadDigest* digest) {
    if (!source || offset < 0 || bytes < 0) return CopyStatus::readError;
    const auto stopped = [&] {
        return stop.stop_requested() || std::chrono::steady_clock::now() >= deadline;
    };
    if (stopped()) return CopyStatus::stopped;
#ifdef _WIN32
    if (_fseeki64(source, offset, SEEK_SET) != 0) return CopyStatus::readError;
#else
    if (fseeko(source, offset, SEEK_SET) != 0) return CopyStatus::readError;
#endif
    std::ofstream output;
    if (!destination.empty()) {
        output.open(destination, std::ios::binary);
        if (!output) return CopyStatus::writeError;
    } else if (!digest) return CopyStatus::writeError;
    crypto_hash_sha256_state hash{};
    static_assert(crypto_hash_sha256_BYTES == UploadDigest{}.size());
    if (digest) crypto_hash_sha256_init(&hash);
    std::array<char, 64 * 1024> buffer;
    while (bytes > 0) {
        if (stopped()) return CopyStatus::stopped;
        const auto n = static_cast<std::size_t>(std::min<std::int64_t>(bytes, buffer.size()));
        if (std::fread(buffer.data(), 1, n, source) != n) return CopyStatus::readError;
        if (output.is_open() && !output.write(buffer.data(), static_cast<std::streamsize>(n))) return CopyStatus::writeError;
        if (digest) crypto_hash_sha256_update(&hash, reinterpret_cast<const unsigned char*>(buffer.data()), n);
        bytes -= static_cast<std::int64_t>(n);
    }
    if (output.is_open()) output.close();
    if (digest && output) crypto_hash_sha256_final(&hash, digest->data());
    return output ? CopyStatus::success : CopyStatus::writeError;
}
} // namespace mb2::mega_service
