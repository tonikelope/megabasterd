#include "http_audit.hpp"
#include "mail_inbox.hpp"
#include "account_email.hpp"
#include "link_clipboard.hpp"
#include <QSignalBlocker>
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTextDocumentFragment>
#include <QTimer>

namespace mb2::desktop {
namespace {
constexpr int maximum = 2 * 1024 * 1024;
bool validId(const QString& id)
{
    static const QRegularExpression safe(QStringLiteral("\\A[A-Za-z0-9_-]{1,128}\\z"));
    return safe.match(id).hasMatch();
}
}

MailInbox::~MailInbox()
{
    for (auto& session : sessions_) session.fill('\0');
    if (reply_) reply_->disconnect(this);
    token_.fill('\0');
}

void MailInbox::clear()
{
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
        reply_->deleteLater();
        reply_.clear();
    }
    network_.clearAccessCache();
    network_.setProxy(QNetworkProxy::applicationProxy());
    token_.fill('\0');
    token_.clear();
    busy_ = more_ = false;
    page_ = requested_ = 1;
    messages_.clear();
    error_.clear();
    selected_ = -1;
    body_.clear();
    emit changed();
}

void MailInbox::open(const QString& address, QByteArray password)
{
    clear();
    if (!validAccountEmail(address) || password.isEmpty()) {
        password.fill('\0');
        error_ = tr("Access denied. Check the mailbox and password.");
        emit changed();
        return;
    }
    address_ = address.toCaseFolded();
    forget(address_);
    auto payload = QJsonDocument(QJsonObject{{"address", address}, {"password", QString::fromUtf8(password)}})
                       .toJson(QJsonDocument::Compact);
    password.fill('\0');
    send(Request::login, "/token", std::move(payload));
}

void MailInbox::send(Request type, const QString& path, QByteArray data)
{
    busy_ = true;
    error_.clear();
#ifdef MB2_DESKTOP_TEST
    // Desktop tests never contact a live mailbox, including when a UI check accidentally submits.
    data.fill('\0');
    emit changed();
    if (fixture_) fixture_(path);
    else received(type, 0, {});
#else
    QNetworkRequest request{QUrl(QString::fromLatin1(provider.api) + path)};
    request.setTransferTimeout(15000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setRawHeader("Accept", "application/ld+json");
    if (type == Request::login) request.setRawHeader("Content-Type", "application/json");
    else if (type != Request::domains) request.setRawHeader("Authorization", "Bearer " + token_);
    network_.setProxy(QNetworkProxy::applicationProxy());
    auto* reply = type == Request::login ? network_.post(request, data) : network_.get(request);
    mb2::audit::monitor(reply, mb2::audit::Service::mail);
    data.fill('\0');
    reply_ = reply;
    reply->setReadBufferSize(maximum + 1);
    connect(reply, &QNetworkReply::readyRead, this, [reply] {
        if (reply->bytesAvailable() > maximum) {
            reply->setProperty("tooLarge", true);
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, type, reply] {
        reply_.clear();
        reply->deleteLater();
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->property("tooLarge").toBool() || code == 413) received(type, 413, {});
        else if (reply->error() != QNetworkReply::NoError) received(type, code == 200 ? 0 : code, {});
        else received(type, code, reply->read(maximum + 1));
    });
    QTimer::singleShot(30000, reply, [reply] { if (reply->isRunning()) reply->abort(); });
    emit changed();
#endif
}

void MailInbox::list(int page)
{
    if (busy_ || !authenticated() || page < 1 || page > 100000 ||
        (page != page_ && page != page_ - 1 && (!more_ || page != page_ + 1))) return;
    selected_ = -1;
    body_.clear();
    requested_ = page;
    send(Request::listing, QStringLiteral("/messages?page=") + QString::number(page));
}

void MailInbox::read(int index)
{
    if (busy_ || !authenticated() || index < 0 || index >= messages_.size()) return;
    const auto id = messages_.at(index).toMap().value("id").toString();
    if (!validId(id)) return;
    selected_ = index;
    body_.clear();
    send(Request::message, QStringLiteral("/messages/") + id);
}

void MailInbox::back()
{
    if (busy_) return;
    selected_ = -1;
    body_.clear();
    error_.clear();
    emit changed();
}

void MailInbox::received(Request type, int status, QByteArray data)
{
    busy_ = false;
    if (type == Request::domains) {
        receiveDomains(status, data);
        return;
    }
    if (status == 401 || status == 403) {
        forget(address_);
        { const QSignalBlocker block(this); clear(); }
        error_ = tr("Access denied. Check the mailbox and password.");
    } else if (status == 429) error_ = tr("Too many requests. Try again later.");
    else if (status == 413 || data.size() > maximum) error_ = tr("The message is too large to display.");
    else if (status != 200) error_ = tr("Could not read the mailbox.");
    else {
        const auto doc = QJsonDocument::fromJson(data);
        data.fill('\0');
        const auto obj = doc.object();
        const auto invalid = tr("The server returned an invalid response.");
        if (type == Request::login) {
            const auto token = obj.value("token").toString();
            static const QRegularExpression safe(QStringLiteral("\\A[A-Za-z0-9._~+/-]{1,8192}=*\\z"));
            if (token.size() > 8192 || !safe.match(token).hasMatch()) error_ = invalid;
            else {
                token_ = token.toLatin1();
                sessions_.insert(address_, token_);
                list(1);
                return;
            }
        } else if (type == Request::listing) {
            const auto values = doc.isArray() ? QJsonValue(doc.array()) : obj.value("hydra:member");
            QVariantList rows;
            if (!values.isArray() || values.toArray().size() > 100) error_ = invalid;
            else for (const auto& entry : values.toArray()) {
                const auto msg = entry.toObject();
                const auto id = msg.value("id").toString();
                if (!validId(id)) { error_ = invalid; break; }
                const auto from = msg.value("from").toObject();
                auto sender = from.value("address").toString();
                const auto name = from.value("name").toString();
                if (!name.isEmpty()) sender = name + " <" + sender + ">";
                const auto date = QDateTime::fromString(msg.value("createdAt").toString(), Qt::ISODate);
                auto subject = msg.value("subject").toString().simplified();
                rows.append(QVariantMap{{"id", id}, {"subject", subject.isEmpty() ? tr("No subject") : subject},
                    {"sender", sender.simplified()}, {"date", QLocale{}.toString(date.toLocalTime(), QLocale::ShortFormat)}});
            }
            if (error_.isEmpty()) {
                messages_ = std::move(rows);
                page_ = requested_;
                // Never follow a server-supplied URL with a Bearer token.
                more_ = !messages_.isEmpty() && (obj.value("hydra:view").toObject().contains("hydra:next") ||
                    obj.value("hydra:totalItems").toInt() > page_ * 30 || (doc.isArray() && messages_.size() == 30));
            }
        } else if (selected_ < 0 || selected_ >= messages_.size() ||
                   obj.value("id").toString() != messages_[selected_].toMap().value("id").toString()) {
            error_ = invalid;
        } else {
            body_ = obj.value("text").toString();
            if (body_.trimmed().isEmpty()) {
                const auto html = obj.value("html").toArray();
                if (!html.isEmpty()) body_ = QTextDocumentFragment::fromHtml(html.first().toString()).toPlainText();
            }
            if (body_.trimmed().isEmpty()) body_ = tr("No plain text available.");
        }
    }
    emit changed();
}

void MailInbox::forget(const QString& address)
{
    auto it = sessions_.find(address);
    if (it != sessions_.end()) {
        it.value().fill('\0');
        sessions_.erase(it);
    }
}

void MailInbox::closeSelection()
{
    stopCollection();
    for (auto& session : sessions_) session.fill('\0');
    sessions_.clear();
    address_.clear();
    domains_.clear();
    domainsReady_ = domainsFailed_ = false;
    domainRows_ = 0;
    clear();
}

void MailInbox::beginSelection()
{
    closeSelection();
    domainPage(1);
}

void MailInbox::domainPage(int page)
{
    domainPage_ = page;
    send(Request::domains, QStringLiteral("/domains?page=") + QString::number(page));
}

void MailInbox::receiveDomains(int status, const QByteArray& data)
{
    const auto doc = QJsonDocument::fromJson(data);
    const auto obj = doc.object();
    const auto values = doc.isArray() ? QJsonValue(doc.array()) : obj.value("hydra:member");
    const auto entries = values.toArray();
    domainsFailed_ = status != 200 || !values.isArray() || entries.size() > 100;
    if (!domainsFailed_) {
        for (const auto& entry : entries) {
            const auto row = entry.toObject();
            const auto domain = row.value("domain").toString().toCaseFolded();
            if (domain.isEmpty() || domain.size() > 253) { domainsFailed_ = true; break; }
            if (row.value("isActive").toBool(true) && !row.value("isPrivate").toBool())
                domains_.insert(domain);
        }
        domainRows_ += entries.size();
        if (!domainsFailed_ && (obj.value("hydra:view").toObject().contains("hydra:next") ||
            obj.value("hydra:totalItems").toInt() > domainRows_ || (doc.isArray() && entries.size() == 30))) {
            if (domainPage_ < 50 && !entries.isEmpty()) {
                domainPage(domainPage_ + 1);
                return;
            }
            domainsFailed_ = true;
        }
    }
    domainsReady_ = true;
    emit changed();
}

int MailInbox::domainStatus(const QString& email) const
{
    if (!domainsReady_ || domainsFailed_) return -1;
    return domains_.contains(email.section('@', -1).toCaseFolded()) ? 1 : 0;
}

void MailInbox::stopCollection()
{
    const auto active = workers_;
    workers_.clear();
    for (auto* worker : active) {
        worker->disconnect(this);
        worker->clear();
        worker->deleteLater();
    }
    combined_.clear();
    pending_.clear();
    sections_.clear();
    emit changed();
}

void MailInbox::copyCombined()
{
    if (!combined_.isEmpty()) AppClipboard::copy(combined_);
}

// Only use tokens acquired by opening individual inboxes in this dialog.
// Two readers share the output budget. Each inbox has one request in flight.
void MailInbox::collect(const QStringList& emails)
{
    if (busy() || gathering() || sessions_.isEmpty()) return;
    stopCollection();
    QSet<QString> unique;
    next_ = 0;
    characters_ = 0;
    for (const auto& address : emails) {
        const auto key = address.toCaseFolded();
        if (unique.contains(key) || !sessions_.contains(key)) continue;
        unique.insert(key);
        pending_.append(key);
        sections_.append(QStringLiteral("=== ") + address + QStringLiteral(" ===\n"));
    }
    const int count = qMin(2, int(pending_.size()));
    for (int i = 0; i < count; ++i) {
        auto* worker = new MailInbox;
        worker->setParent(this);
        workers_.insert(worker);
#ifdef MB2_DESKTOP_TEST
        if (setupWorker_) setupWorker_(*worker);
#endif
        connect(worker, &MailInbox::changed, this, [this, worker] {
            if (worker->busy()) return;
            // Do not reenter received() on synchronous errors or test responses.
#ifdef MB2_DESKTOP_TEST
            const int delay = 0;
#else
            const int delay = 350;
#endif
            QTimer::singleShot(delay, worker, [this, worker] {
                if (workers_.contains(worker)) advance(worker);
            });
        });
        nextMailbox(worker);
    }
    emit changed();
}

void MailInbox::nextMailbox(MailInbox* worker)
{
    if (next_ >= pending_.size()) { retire(worker); return; }
    {
        const QSignalBlocker block(worker);
        worker->clear();
    }
    worker->section_ = next_++;
    worker->seen_.clear();
    worker->address_ = pending_.at(worker->section_);
    worker->token_ = sessions_.value(worker->address_);
    worker->list(1);
}

void MailInbox::retire(MailInbox* worker)
{
    workers_.remove(worker);
    worker->disconnect(this);
    worker->clear();
    worker->deleteLater();
    if (workers_.isEmpty()) {
        combined_ = sections_.join('\n').trimmed();
        sections_.clear();
        pending_.clear();
        emit changed();
    }
}

void MailInbox::advance(MailInbox* worker)
{
    auto& section = sections_[worker->section_];
    if (!worker->error_.isEmpty()) {
        section += worker->error_ + '\n';
        if (!worker->authenticated()) {
            forget(worker->address_);
            if (address_ == worker->address_) clear();
        }
        nextMailbox(worker);
        return;
    }
    if (worker->selected_ >= 0) {
        const auto msg = worker->messages_.at(worker->selected_).toMap();
        const auto item = msg.value("date").toString() + "  " + msg.value("sender").toString() +
            '\n' + msg.value("subject").toString() + "\n\n" + worker->body_ + "\n\n";
        characters_ += item.size();
        if (characters_ > 8 * 1024 * 1024) {
            stopCollection();
            combined_ = tr("The message is too large to display.");
            emit changed();
            return;
        }
        section += item;
    }
    const int index = worker->selected_ + 1;
    if (index < worker->messages_.size()) {
        const auto id = worker->messages_[index].toMap().value("id").toString();
        if (!worker->seen_.contains(id)) {
            worker->seen_.insert(id);
            worker->read(index);
            return;
        }
        section += tr("The server returned an invalid response.") + '\n';
    } else if (worker->more_ && worker->page_ < 100000) {
        worker->list(worker->page_ + 1);
        return;
    } else if (worker->seen_.isEmpty()) {
        section += QCoreApplication::translate("MailInboxDialog", "No messages") + '\n';
    }
    nextMailbox(worker);
}
} // namespace mb2::desktop
