// Deterministic interruption schedules. Never use a user's profile or files.
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <random>
#include <iostream>

static bool verifyCutSchedule(unsigned seed)
{
    using namespace mb2;
    using namespace mega_service;
    namespace cleanup = mb2::desktop::cleanup;
    std::mt19937 rng(seed);
    QTemporaryDir temp;
    if (!temp.isValid()) return false;
    const auto path = temp.filePath("file [test] 01.bin");
    const auto local = std::filesystem::path(path.toStdU16String());
    const int block = 1 + int(rng() % 32768);
    const int size = block * (2 + int(rng() % 5)) + int(rng() % 3) - 1;
    QByteArray data(size, Qt::Uninitialized);
    for (auto& byte : data) byte = char(rng() & 255);
    QFile source(path);
    if (!source.open(QIODevice::NewOnly | QIODevice::WriteOnly) || source.write(data) != size) return false;
    source.close();
    const auto intact = [&] {
        QFile original(path);
        return original.open(QIODevice::ReadOnly) && original.readAll() == data;
    };
    const auto plan = [&] { return prepareUploadParts(inspectUploads({local}), block, 0, {}, {}); };
    const auto count = (size + block - 1) / block;
    const bool retire = rng() % 2, erase = rng() % 2;
    for (int attempt = 0, attempts = 1 + int(rng() % 4); attempt < attempts; ++attempt) {
        auto jobs = plan();
        if (int(jobs.items.size()) != count) return false;
        core::StopSource halt;
        auto keep = std::make_shared<std::atomic_bool>(rng() % 2);
        const int stopAt = 1 + int(rng() % count);
        auto staged = cleanup::prepare(jobs, true, retire, erase, halt.get_token(),
            [&](const UploadItem& item, cleanup::Phase phase, double) {
                if (item.part.index == stopAt && phase == cleanup::Phase::written) halt.request_stop();
            }, keep);
        if (staged || jobs.error != PlanError::cancelled || !intact()) return false;
        const auto entries = QDir(temp.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        if (entries.size() != 1 + int(keep->load())) return false;
    }
    auto jobs = plan();
    auto staged = cleanup::prepare(jobs, true, retire, erase, {});
    if (!staged || jobs.error != PlanError::none || !intact()) return false;
    cleanup::accept(staged);
    QByteArray joined;
    for (const auto& job : jobs.items) {
        QFile piece(QString::fromStdU16String(job.source.u16string()));
        if (!piece.open(QIODevice::ReadOnly) || erase != !job.removeVersion.empty()) return false;
        joined += piece.readAll();
    }
    if (joined != data || bool(jobs.items.front().retireOriginal) != retire) return false;
    // A replacement with the same length must defeat both cleanup permissions.
    QFile replacement(QString::fromStdU16String(jobs.items.back().source.u16string()));
    if (!replacement.rename(temp.filePath("saved.bin"))) return false;
    QFile newer(QString::fromStdU16String(jobs.items.back().source.u16string()));
    if (!newer.open(QIODevice::NewOnly | QIODevice::WriteOnly) ||
        newer.write(QByteArray(replacement.size(), 'x')) != replacement.size()) return false;
    newer.close();
    return (!retire || !jobs.items.front().retireOriginal()) &&
           !cleanup::removePublished(jobs.items.back(), true, {}) && newer.exists() && intact();
}
