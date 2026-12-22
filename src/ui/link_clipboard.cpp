#include "link_clipboard.hpp"

#include <QApplicationStatic>
#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QUuid>

namespace mb2::desktop {

Q_APPLICATION_STATIC(AppClipboard, appClipboard)

AppClipboard& AppClipboard::instance() { return *appClipboard; }

// GUI-thread registry. Workers only inspect the stop token. A callback can be
// dropped on shutdown, on disconnect, or when its receiver disappears.
static QList<std::weak_ptr<AppClipboard::Work>> jobs;
static std::weak_ptr<AppClipboard::Work> clipboardJob;

static void updateJobs()
{
    jobs.removeIf([](const auto& weak) {
        const auto job = weak.lock();
        return !job || job->stop.stop_requested();
    });
    emit AppClipboard::instance().workChanged();
}

AppClipboard::Request AppClipboard::beginWork(const QString& label)
{
    Request job(new Work{}, [](Work* work) {
        delete work;
        if (auto* app = QCoreApplication::instance(); app && !QCoreApplication::closingDown())
            QMetaObject::invokeMethod(app, updateJobs, Qt::QueuedConnection);
    });
    job->label = label;
    jobs.append(job);
    emit instance().workChanged();
    return job;
}

AppClipboard::Request AppClipboard::beginRequest(const QString& label)
{
    static const auto watch = connect(QGuiApplication::clipboard(), &QClipboard::dataChanged,
                                      &instance(), &AppClipboard::discard);
    (void)watch;
    discard();
    auto request = beginWork(label.isEmpty() ? QCoreApplication::translate("Main", "Reading…") : label);
    clipboardJob = request;
    return request;
}

AppClipboard::Request AppClipboard::pending() { return clipboardJob.lock(); }
bool AppClipboard::current(const Request& request) { return request && request == pending(); }

void AppClipboard::discard()
{
    auto job = pending();
    clipboardJob.reset();
    if (job) job->stop.request_stop();
    emit instance().invalidated();
    if (job) updateJobs();
}

void AppClipboard::cancelWork()
{
    if (jobs.isEmpty()) return;
    auto job = jobs.last().lock();
    if (!job) { updateJobs(); return; }
    if (current(job)) discard();
    else {
        job->stop.request_stop();
        updateJobs();
    }
    if (job->ownedJob) job->ownedJob->request_stop();
}

QString AppClipboard::workLabel()
{
    // A worker can finish before its queued cleanup reaches the GUI.
    // Prune expired entries when revealing the underlying operation so
    // cancelWork targets the displayed job. A click on a stale label must
    // never fall through to a different job.
    while (!jobs.isEmpty()) {
        if (const auto job = jobs.last().lock(); job && !job->stop.stop_requested())
            return job->label;
        jobs.removeLast();
    }
    return {};
}

void AppClipboard::describe(const Request& request, const QString& label)
{
    if (!request || request->label == label) return;
    request->label = label;
    emit instance().workChanged();
}

void AppClipboard::copyPublicLinks(const QString& text, qsizetype count)
{
    if (count < 1) return;
    // A single formatted link can include several lines of file metadata.
    const auto feedback = count == 1
        ? QCoreApplication::translate("mb2::desktop::AccountController", "Public link copied.")
        : QCoreApplication::translate("mb2::desktop::AccountController", "Links copied") +
          QStringLiteral(" / ") + QString::number(count);
    copy(text, feedback);
}

void AppClipboard::copy(const QString& text, const QString& feedback, bool notify)
{
    if (text.isEmpty()) return;
    auto* clipboard = QGuiApplication::clipboard();
    auto* data = new QMimeData;
    data->setText(text);
    // Keep application copies out of automatic link detection.
    const auto marker = QUuid::createUuid().toRfc4122();
    data->setData(linkClipboardTag, marker);
    discard();
    clipboard->setMimeData(data);
    // Only signal our own writes. Never read or echo another application's text.
    if (!notify) return;
    // The native clipboard may expose a new QMimeData wrapper for this write.
    const auto* current = clipboard->mimeData();
    if (current && (current == data || current->data(linkClipboardTag) == marker))
        emit instance().copied(feedback);
}

} // namespace mb2::desktop
