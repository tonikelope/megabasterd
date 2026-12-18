#pragma once

#include "mail_provider.hpp"
#include <QUrl>
#include <QHash>
#include <QSet>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QNetworkProxy>
#include <QVariantList>

namespace mb2::desktop {

// One explicitly opened mailbox. Tokens and message contents never enter the account database.
class MailInbox final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString providerName READ providerName CONSTANT)
    Q_PROPERTY(QUrl website READ website CONSTANT)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool authenticated READ authenticated NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QVariantList messages READ messages NOTIFY changed)
    Q_PROPERTY(int page READ page NOTIFY changed)
    Q_PROPERTY(bool more READ more NOTIFY changed)
    Q_PROPERTY(int selected READ selected NOTIFY changed)
    Q_PROPERTY(QString body READ body NOTIFY changed)
    Q_PROPERTY(int authorizedCount READ authorizedCount NOTIFY changed)
    Q_PROPERTY(bool gathering READ gathering NOTIFY changed)
    Q_PROPERTY(QString combined READ combined NOTIFY changed)
    Q_PROPERTY(bool domainsReady READ domainsReady NOTIFY changed)
public:
    // This adapter speaks the Mail.tm protocol. Legacy MegaDoctor inboxes
    // always use it, irrespective of the default chosen for new mailboxes.
    static constexpr auto provider = mail::mailTm;
    QString providerName() const { return QString::fromLatin1(provider.name); }
    QUrl website() const { return QUrl(QString::fromLatin1(provider.website)); }
    ~MailInbox() override;
    bool busy() const { return busy_; }
    bool authenticated() const { return !token_.isEmpty(); }
    QString error() const { return error_; }
    QVariantList messages() const { return messages_; }
    int page() const { return page_; }
    bool more() const { return more_; }
    int selected() const { return selected_; }
    QString body() const { return body_; }

    int authorizedCount() const { return sessions_.size(); }
    bool gathering() const { return !workers_.isEmpty(); }
    QString combined() const { return combined_; }
    bool domainsReady() const { return domainsReady_; }
    Q_INVOKABLE int domainStatus(const QString& email) const;
    Q_INVOKABLE void beginSelection();
    Q_INVOKABLE void closeSelection();
    Q_INVOKABLE void collect(const QStringList& emails);
    Q_INVOKABLE void stopCollection();
    Q_INVOKABLE void copyCombined();
    void open(const QString& address, QByteArray password);
    Q_INVOKABLE void clear();
    Q_INVOKABLE void list(int page);
    Q_INVOKABLE void read(int index);
    Q_INVOKABLE void back();
signals:
    void changed();
private:
    enum class Request { login, listing, message, domains };
    void domainPage(int page);
    void receiveDomains(int status, const QByteArray& data);
    void advance(MailInbox* worker);
    void nextMailbox(MailInbox* worker);
    void retire(MailInbox* worker);
    void forget(const QString& address);
    QHash<QString, QByteArray> sessions_;
    QString address_, combined_;
    QStringList pending_, sections_;
    QSet<MailInbox*> workers_;
    QSet<QString> domains_, seen_;
    int next_ = 0, section_ = -1, domainPage_ = 0, domainRows_ = 0;
    qsizetype characters_ = 0;
    bool domainsReady_ = false, domainsFailed_ = false;
    void send(Request type, const QString& path, QByteArray data = {});
    void received(Request type, int status, QByteArray data);
    QNetworkAccessManager network_;
    QPointer<QNetworkReply> reply_;
    QByteArray token_;
    QString error_, body_;
    QVariantList messages_;
    int selected_ = -1, page_ = 1, requested_ = 1;
    bool busy_ = false, more_ = false;
#ifdef MB2_DESKTOP_TEST
    friend struct AccountTest;
    std::function<void(QString)> fixture_;
    std::function<void(MailInbox&)> setupWorker_;
#endif
};
} // namespace mb2::desktop
