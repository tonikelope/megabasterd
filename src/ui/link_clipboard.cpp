#include "link_clipboard.hpp"

#include <QApplicationStatic>
#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QUuid>

namespace mb2::desktop {

Q_APPLICATION_STATIC(AppClipboard, appClipboard)

AppClipboard& AppClipboard::instance() { return *appClipboard; }

static quint64 revision = 0;

quint64 AppClipboard::beginRequest()
{
    static const auto watch = connect(QGuiApplication::clipboard(), &QClipboard::dataChanged,
                                      &instance(), [] { ++revision; });
    (void)watch;
    return ++revision;
}

bool AppClipboard::current(quint64 request) { return request == revision; }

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
    ++revision;
    clipboard->setMimeData(data);
    // Only signal our own writes. Never read or echo another application's text.
    if (!notify) return;
    // The native clipboard may expose a new QMimeData wrapper for this write.
    const auto* current = clipboard->mimeData();
    if (current && (current == data || current->data(linkClipboardTag) == marker))
        emit instance().copied(feedback);
}

} // namespace mb2::desktop
