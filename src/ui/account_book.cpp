#include "account_book.hpp"
#include <utility>
#include <QScopedValueRollback>
#include "account_backup.hpp"
#include "sealed_file.hpp"
#include "account_controller.hpp"
#include "account_email.hpp"
#include "transfer_controller.hpp"
#include "desktop_preferences.hpp"
#include "download_name.hpp"
#include "link_clipboard.hpp"
#include <map>
#include <algorithm>
#include <tuple>

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QGuiApplication>
#include <QLocale>
#include <limits>
#include <QPointer>

#include <QSet>
#include <QSettings>
#include <QUuid>

namespace mb2::desktop {
namespace {
using platform::CredentialStatus;
enum TreeRole { KindRole = Qt::UserRole + 1, SizeRole, PathRole, LinkRole, HandleRole, RemoteRole, SdkRole, ParentRole, BytesRole };
// Legacy MegaDoctor snapshots use the MEGAcmd H: prefix. Never use a
// public link ID or a display path as the identity of a private node.
quint64 nodeIdentity(const QModelIndex& item)
{
    if (item.data(RemoteRole).toBool()) return item.data(SdkRole).toULongLong();
    auto handle = item.data(HandleRole).toString();
    if (handle.startsWith(QStringLiteral("H:"))) handle.remove(0, 2);
    return mega_service::MegaAccountSession::decodePublicHandle(handle.toStdString()).value_or(0);
}

QString sizeLabel(const QLocale& locale, qint64 bytes)
{
    return bytes < 0 ? QStringLiteral("—") : locale.formattedDataSize(bytes);
}

constexpr auto maxAccounts = backup::maxAccounts;
constexpr int maxText = 8 * 1024 * 1024;

platform::CredentialId key(const QByteArray& id)
{
    return {platform::CredentialKind::importedAccount, {id.constData(), static_cast<std::size_t>(id.size())}};
}

std::shared_ptr<const platform::Secret> backupPassphrase(const QString& text)
{
    sealed::Buffer encoded{text.toUtf8()};
    return std::make_shared<platform::Secret>(
        std::as_bytes(std::span(encoded.data.constData(), static_cast<size_t>(encoded.data.size()))));
}

bool storeAccount(const QByteArray& id, const QString& email, const platform::Secret& secret)
{
    const auto password = secret.bytes();
    auto payload = email.toUtf8();
    payload.append('\n').append(reinterpret_cast<const char*>(password.data()), static_cast<qsizetype>(password.size()));
    const auto status = platform::writeCredential(key(id),
        std::as_bytes(std::span(payload.constData(), static_cast<std::size_t>(payload.size()))));
    payload.fill('\0');
    return status == CredentialStatus::success;
}

} // namespace

AccountBook::AccountBook(AccountController& owner, QString indexPath)
    : owner_(owner), accountLinks_(owner), checks_(owner), indexPath_(std::move(indexPath))
{
    connect(owner_.queue_, &UploadQueue::allocationLoginStarted, this, &AccountBook::trackOnDemandSession);
    recoveryTimer_.setSingleShot(true);
    connect(&recoveryTimer_, &QTimer::timeout, this, &AccountBook::recoverUploads);
    const auto wake = [this] {
        auto* queue = owner_.queue_;
        if ((!queue->reconnect_.empty() || !queue->pendingRequests_.empty() || !neededDownloads_.empty()) && !recoveryTimer_.isActive())
            recoveryTimer_.start(0);
    };
    connect(owner_.queue_, &UploadQueue::restored, this, wake);
    connect(owner_.queue_, &UploadQueue::changed, this, wake);
    connect(owner_.queue_, &UploadQueue::allocationChanged, this, wake);
    connect(&owner_, &AccountController::uploadOwnersChanged, this, wake);
    connect(this, &AccountBook::added, this, wake);
    connect(this, &AccountBook::passwordsUpdated, this, [this, wake] { attempted_.clear(); retrySeconds_.clear(); wake(); });
    trimTimer_.setInterval(1000);
    connect(&trimTimer_, &QTimer::timeout, this, &AccountBook::trimOnDemandSessions);
    connect(&AppClipboard::instance(), &AppClipboard::invalidated, this, [this] {
        // A newer copy in any application wins while login or publication is
        // pending. Observe the change only, never read the clipboard contents.
        ++linkSerial_;
        disconnect(linkLogin_);
    });
    // Keep only opaque local IDs here. The encrypted tree and free space remain
    // usable offline while a changed account waits for a verified refresh.
    if (!indexPath_.isEmpty())
        refreshFlags_ = std::make_unique<QSettings>(indexPath_ + ".refresh.ini", QSettings::IniFormat);
    connect(&owner_, &AccountController::temporaryDriveClosed, this, [this](AccountController* account) {
        if (searching_ || !matches_.isEmpty()) cancelSearch();
        if (target_ == account) showContents(nullptr);
        else if (destination_ == account) loadFolders(nullptr);
    });
    tree_.setItemRoleNames({{Qt::DisplayRole, "nodeName"}, {KindRole, "folder"}, {SizeRole, "sizeLabel"},
                           {PathRole, "fullPath"}, {LinkRole, "linkId"}, {HandleRole, "handleId"},
                           {RemoteRole, "remote"}, {SdkRole, "sdkId"}, {ParentRole, "parentId"}, {BytesRole, "nodeBytes"}});
    pool_.setMaxThreadCount(1);
    pool_.setExpiryTimeout(2000);
}

AccountBook::~AccountBook() { folderStop_.request_stop(); treeStop_.request_stop(); searchStop_.request_stop(); pool_.waitForDone(); }

void AccountBook::reset()
{
    draft_.clear();
    updates_.clear();
    doctorSource_.clear();
    fingerprint_.clear();
    message_.clear();
}

void AccountBook::clear()
{
    if (busy_) return;
    reset();
    emit changed();
}

void AccountBook::preview(const QString& text, const QVariantList& sessions)
{
    if (busy_) return;
    reset();
    if (text.size() > maxText) message_ = tr("The list is too large.");
    else {
        QSet<QString> seen;
        QHash<QString, AccountController*> existing;
        for (const auto& item : sessions) {
            auto* account = qobject_cast<AccountController*>(item.value<QObject*>());
            if (!account || account->accountName().isEmpty()) continue;
            const auto email = account->accountName().toCaseFolded();
            const bool editable = account->parent() == &owner_ && account->imported() &&
                !account->signedIn() && !account->busy() && !account->shuttingDown_ &&
                (!account->remembered() || canSave_);
            // Do not guess which row should change when two sessions have the same address.
            existing.insert(email, editable && !existing.contains(email) ? account : nullptr);
        }
        int lines = 0;
        QStringView input(text);
        if (input.startsWith(QChar::ByteOrderMark)) input = input.sliced(1);
        for (auto line : input.tokenize(u'\n')) {
            if (line.endsWith(u'\r')) line.chop(1);
            if (line.trimmed().isEmpty()) continue;
            if (++lines > maxAccounts) {
                reset();
                message_ = tr("The list is too large.");
                break;
            }
            const auto split = line.indexOf(u'#');
            const auto email = split < 0 ? QStringView{} : line.first(split).trimmed();
            const auto password = line.sliced(split + 1);
            if (!validAccountEmail(email) || password.isEmpty() || password.size() > 1024 ||
                password.contains(QChar::Null) || password.contains(u'\r')) continue;
            const auto normalized = email.toString().toCaseFolded();
            if (seen.contains(normalized)) continue;
            seen.insert(normalized);
            auto bytes = password.toUtf8();
            auto secret = std::make_shared<platform::Secret>(
                std::as_bytes(std::span(bytes.constData(), static_cast<std::size_t>(bytes.size()))));
            bytes.fill('\0');
            const auto found = existing.constFind(normalized);
            if (found == existing.cend()) {
                draft_.append(Entry{email.toString(), std::move(secret), {}});
            } else if (auto* account = found.value(); account &&
                       !std::ranges::equal(secret->bytes(), account->importedPassword_->bytes())) {
                updates_.append(Update{account, {account->accountName_, account->importedPassword_,
                                               account->importId_}, std::move(secret)});
            }
        }
    }
    emit changed();
}

void AccountBook::publish(const QList<Entry>& entries)
{
    QVariantList batch;
    batch.reserve(entries.size());
    const QSettings settings;
    for (const auto& entry : entries) {
        auto* session = static_cast<AccountController*>(owner_.createSession());
        session->accountName_ = entry.email;
        session->importedPassword_ = entry.password;
        session->importId_ = entry.id;
        const auto key = accountKey(entry.email);
        session->excluded_ = settings.value(QStringLiteral("allocationExcluded/") +
                                           QString::fromLatin1(key), entry.excluded).toBool();
        if (!entry.id.isEmpty()) {
            session->cacheLocation_ = {QFileInfo(indexPath_).absolutePath(), entry.id, entry.imported};
            session->snapshot_ = entry.snapshot;
            if (refreshFlags_)
                session->refreshPending_ = refreshFlags_->contains(QString::fromLatin1(entry.id));
        }
        connect(session, &AccountController::contentsUpdated, this, [this, session] {
            if (!session->refreshPending_ || !session->snapshot_) return;
            session->refreshPending_ = false;
            if (refreshFlags_ && session->remembered())
                refreshFlags_->remove(QString::fromLatin1(session->importId_));
        });
        batch.append(QVariant::fromValue(static_cast<QObject*>(session)));
    }
    if (!batch.isEmpty()) emit added(batch);
}

void AccountBook::exportBackup(const QUrl& file, const QString& password, const QVariantList& selected)
{
    if (busy_) return;
    reset();
    QList<backup::Account> rows;
    QSet<QString> seen;
    const auto fail = [this] {
        message_ = tr("Could not save the backup. Choose a new file name.");
        emit changed();
    };
    if (!file.isLocalFile() || password.isEmpty() || password.size() > 1024 ||
        selected.isEmpty() || selected.size() > maxAccounts) return fail();
    rows.reserve(selected.size());
    for (const auto& item : selected) {
        const auto* account = qobject_cast<AccountController*>(item.value<QObject*>());
        if (!account || account->parent() != &owner_ || !account->imported() || account->shuttingDown_)
            return fail();
        const auto name = account->accountName().toCaseFolded();
        if (seen.contains(name)) return fail();
        seen.insert(name);
        rows.append(backup::Account{account->accountName(), account->importedPassword_});
    }
    busy_ = true;
    emit changed();
    const auto work = AppClipboard::beginWork(QCoreApplication::translate("AccountBackupDialog", "Export accounts"));
    pool_.start([this, work, path = file.toLocalFile(), pass = backupPassphrase(password), rows = std::move(rows)] {
        bool ok = false;
        try { ok = backup::save(path, rows, *pass, work->stop.get_token()); }
        catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, work, ok] {
            busy_ = false;
            if (!ok && !work->stop.stop_requested()) message_ = tr("Could not save the backup. Choose a new file name.");
            emit changed();
            if (ok) emit backupSaved();
        }, Qt::QueuedConnection);
    });
}

void AccountBook::previewBackup(const QUrl& file, const QString& password, const QVariantList& sessions)
{
    if (busy_) return;
    reset();
    if (!file.isLocalFile() || password.isEmpty() || password.size() > 1024) {
        message_ = tr("Incorrect password or invalid backup.");
        emit changed();
        return;
    }
    QSet<QString> seen;
    for (const auto& item : sessions)
        if (auto* account = qobject_cast<AccountController*>(item.value<QObject*>()))
            seen.insert(account->accountName().toCaseFolded());
    busy_ = true;
    message_ = tr("Reading accounts…");
    emit changed();
    const auto work = AppClipboard::beginWork(message_);
    pool_.start([this, work, seen, path = file.toLocalFile(), pass = backupPassphrase(password)] {
        std::optional<QList<backup::Account>> rows;
        try { if (!work->stop.stop_requested()) rows = backup::load(path, *pass); }
        catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, work, seen, rows = std::move(rows)] {
            busy_ = false;
            message_.clear();
            if (work->stop.stop_requested()) { emit changed(); return; }
            if (!rows) message_ = tr("Incorrect password or invalid backup.");
            else {
                // Use the existing encrypted account book for persistence.
                // No session, node, routing preference or quota is restored.
                const auto empty = std::make_shared<const cache::Imported>();
                for (const auto& row : *rows)
                    if (!seen.contains(row.email.toCaseFolded()))
                        draft_.append(Entry{row.email, row.password, {}, {}, empty});
                if (draft_.isEmpty()) message_ = tr("No new accounts found.");
                else if (draft_.size() != rows->size())
                    message_ = tr("Skipped accounts") + "  /  " + QLocale{}.toString(rows->size() - draft_.size());
            }
            emit changed();
        }, Qt::QueuedConnection);
    });
}

void AccountBook::previewDoctor(const QUrl& folder, const QVariantList& sessions)
{
    if (busy_ || !canSave_ || !folder.isLocalFile()) return;
    readDoctor(folder.toLocalFile(), sessions, {});
}

void AccountBook::unlockDoctor(const QString& password, const QVariantList& sessions)
{
    if (busy_ || !canSave_ || !doctorPasswordRequired() || password.isEmpty() || password.size() > 1024) return;
    readDoctor(doctorSource_, sessions, backupPassphrase(password));
}

void AccountBook::readDoctor(QString directory, const QVariantList& sessions, std::shared_ptr<const platform::Secret> pass)
{
    reset();
    QSet<QString> seen;
    for (const auto& item : sessions)
        if (auto* account = qobject_cast<AccountController*>(item.value<QObject*>()))
            seen.insert(account->accountName().toCaseFolded());
    busy_ = true;
    message_ = tr("Reading accounts…");
    emit changed();
    const auto work = AppClipboard::beginWork(message_);
    pool_.start([this, work, seen, directory, pass = std::move(pass)]() mutable {
        auto result = std::make_shared<doctor::Batch>();
        const bool supplied = bool(pass);
        bool ask = false;
        try { *result = doctor::read(directory, seen, pass.get(), work->stop.get_token()); }
        catch (const doctor::PasswordRequired&) { ask = true; }
        catch (const std::exception&) { result.reset(); }
        pass.reset();
        QMetaObject::invokeMethod(this, [this, work, directory, result, supplied, ask] {
            busy_ = false;
            if (work->stop.stop_requested()) { message_.clear(); emit changed(); return; }
            if (ask || (!result && supplied)) {
                doctorSource_ = directory;
                message_ = ask ? QString{} : tr("Incorrect password or invalid backup.");
            } else if (!result) message_ = tr("The folder is incomplete, encrypted, or unreadable. No accounts were imported.");
            else if (result->accounts.isEmpty()) message_ = tr("No new accounts found.");
            else if (result->accounts.size() + ids_.size() > maxAccounts) message_ = tr("The list is too large.");
            else {
                doctorSource_ = directory;
                fingerprint_ = result->fingerprint;
                for (const auto& row : std::as_const(result->accounts)) {
                    const auto& info = row.data->info;
                    draft_.append(Entry{row.email, row.password, {}, info.updated ? std::optional{info} : std::nullopt,
                                        row.data, row.excluded});
                }
                const auto field = [](const QString& name, int count) {
                    return name + QStringLiteral("  /  ") + QLocale{}.toString(count);
                };
                message_ = QStringList{field(tr("Nodes"), result->nodes),
                    field(QCoreApplication::translate("mb2::desktop::AccountController", "Public links"), result->links),
                    field(tr("Cached free space"), result->spaces),
                    field(tr("Excluded from automatic allocation"), result->exclusions),
                    field(tr("Skipped accounts"), result->skipped),
                    field(tr("Unmatched records"), result->unmatched)}.join(u'\n');
            }
            emit changed();
        }, Qt::QueuedConnection);
    });
}

void AccountBook::apply(bool remember, bool update)
{
    const auto changes = update ? updates_ : QList<Update>{};
    if (busy_ || (draft_.isEmpty() && changes.isEmpty())) return;
    if (remember && !canSave_) {
        message_ = tr("Could not save the accounts. Check the system credential store.");
        emit changed();
        return;
    }
    if (!doctorSource_.isEmpty() && (!remember || update)) return;
    if (remember && ids_.size() + draft_.size() > maxAccounts) {
        message_ = tr("The list is too large.");
        emit changed();
        return;
    }
    const QSet<QByteArray> known(ids_.cbegin(), ids_.cend());
    for (const auto& change : changes) {
        const auto* account = change.account.data();
        if (!account || account->parent() != &owner_ || account->signedIn() || account->busy() ||
            account->shuttingDown_ || account->accountName_ != change.prior.email ||
            account->importId_ != change.prior.id || account->importedPassword_ != change.prior.password ||
            (account->remembered() && (!canSave_ || !known.contains(account->importId_)))) {
            reset();
            message_ = AccountController::tr("This action is unavailable in the current session.");
            emit changed();
            return;
        }
    }
    if (!remember && changes.isEmpty()) {
        publish(draft_);
        reset();
        emit changed();
        return;
    }
    busy_ = true;
    for (const auto& change : changes) change.account->busy_ = true;
    for (const auto& change : changes) emit change.account->stateChanged();
    emit changed();
    pool_.start([this, entries = draft_, ids = ids_, store = store_, source = doctorSource_,
                 expected = fingerprint_, changes, remember]() mutable {
        [[maybe_unused]] platform::CredentialBatch vaultBatch;
        if (!source.isEmpty()) {
            bool same = false;
            try { same = doctor::fingerprint(source) == expected; } catch (const std::exception&) {}
            if (!same) {
                QMetaObject::invokeMethod(this, [this] {
                    busy_ = false;
                    reset();
                    message_ = tr("The source changed. Select the folder again.");
                    emit changed();
                }, Qt::QueuedConnection);
                return;
            }
        }
        const auto initial = ids.size();
        bool ok = true, recovered = true;
        if (remember) {
            for (auto& entry : entries) {
                entry.id = QUuid::createUuid().toRfc4122().toHex();
                if (entry.imported) store.records.insert(entry.id, doctor::Account{entry.email, entry.password, entry.imported, entry.excluded});
                else if (!storeAccount(entry.id, entry.email, *entry.password)) { ok = false; break; }
                ids.append(entry.id);
            }
        }
        // Update in place. The opaque account IDs bind queued work, exclusions and cached trees.
        // Only a signed-out, persistent row can invalidate a previously saved SDK session.
        QList<Entry> written;
        std::vector<std::pair<QByteArray, platform::Secret>> sessions;
        auto session = [](const QByteArray& id) {
            return platform::CredentialId{platform::CredentialKind::megaSession,
                {id.constData(), static_cast<std::size_t>(id.size())}};
        };
        bool rewrite = ids.size() != initial;
        for (const auto& change : changes) {
            if (!ok) break;
            const auto& row = change.prior;
            if (row.id.isEmpty()) continue;
            const auto id = sessionKey(accountKey(row.email));
            auto previous = platform::readCredential(session(id));
            if (previous.status == CredentialStatus::success) {
                if (platform::eraseCredential(session(id)) != CredentialStatus::success) { ok = false; break; }
                sessions.emplace_back(id, std::move(previous.secret));
            } else if (previous.status != CredentialStatus::notFound) { ok = false; break; }
            auto stored = store.records.find(row.id);
            if (stored != store.records.end()) {
                stored->password = change.replacement;
                rewrite = true;
            } else {
                if (!storeAccount(row.id, row.email, *change.replacement)) { ok = false; break; }
                written.append(row);
            }
        }
        if (ok && rewrite) ok = store.save(indexPath_, ids);
        if (!ok) {
            for (auto i = initial; i < ids.size(); ++i) {
                if (store.records.contains(ids.at(i))) continue;
                const auto status = platform::eraseCredential(key(ids.at(i)));
                if (status != CredentialStatus::success && status != CredentialStatus::notFound) recovered = false;
            }
            for (const auto& row : written)
                if (!storeAccount(row.id, row.email, *row.password)) recovered = false;
            for (const auto& [id, value] : sessions)
                if (platform::writeCredential(session(id), value.bytes()) != CredentialStatus::success) recovered = false;
        }
        QMetaObject::invokeMethod(this, [this, ok, entries, ids, store, changes, recovered] {
            for (const auto& change : changes) {
                if (!change.account) continue;
                if (ok) {
                    change.account->importedPassword_ = change.replacement;
                    change.account->mfaRequired_ = false;
                    change.account->refreshPending_ = true;
                    change.account->checkState_.reset();
                    if (refreshFlags_ && change.account->remembered() && change.account->snapshot_)
                        refreshFlags_->setValue(QString::fromLatin1(change.account->importId_), true);
                    change.account->message_.clear();
                }
                change.account->busy_ = false;
            }
            if (ok) {
                ids_ = ids;
                store_ = store;
                reset();
            } else {
                if (!recovered) canSave_ = false;
                message_ = tr("Could not save the accounts. Check the system credential store.");
            }
            for (const auto& change : changes)
                if (change.account) emit change.account->stateChanged();
            busy_ = false;
            if (ok) {
                publish(entries);
                if (!changes.isEmpty()) emit passwordsUpdated();
            }
            emit changed();
        }, Qt::QueuedConnection);
    });
}

void AccountBook::load()
{
    if (busy_ || !ids_.isEmpty() || !QFile::exists(indexPath_)) return;
    busy_ = true;
    emit changed();
    pool_.start([this] {
        QList<QByteArray> ids;
        [[maybe_unused]] platform::CredentialBatch vaultBatch;
        QList<Entry> entries;
        QSet<QString> names;
        doctor::Store store;
        bool valid = store.load(indexPath_, ids);
        for (const auto& line : std::as_const(ids)) {
            if (!valid) break;
            const auto row = store.records.constFind(line);
            if (row != store.records.cend()) {
                const auto name = row->email.toCaseFolded();
                if (names.contains(name)) { valid = false; break; }
                names.insert(name);
                cache::Location location{QFileInfo(indexPath_).absolutePath(), line, row->data};
                entries.append(Entry{row->email, row->password, line, location.read(), row->data, row->excluded});
                continue;
            }
            const auto stored = platform::readCredential(key(line));
            if (stored.status != CredentialStatus::success) continue;
            const auto bytes = stored.secret.bytes();
            const QByteArrayView data(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
            const auto split = data.indexOf('\n');
            if (split < 1 || split + 1 >= data.size()) continue;
            const auto email = QString::fromUtf8(data.first(split));
            if (!validAccountEmail(email) || names.contains(email.toCaseFolded())) continue;
            names.insert(email.toCaseFolded());
            cache::Location location{QFileInfo(indexPath_).absolutePath(), line};
            entries.append(Entry{email, std::make_shared<platform::Secret>(bytes.subspan(split + 1)), line,
                                 location.read()});
        }
        QMetaObject::invokeMethod(this, [this, valid, ids, entries, store] {
            busy_ = false;
            canSave_ = valid && ids.size() == entries.size();
            if (valid) {
                ids_ = ids;
                store_ = store;
                if (!canSave_) message_ = tr("Some saved accounts are unavailable.");
                publish(entries);
            } else message_ = tr("Could not load the saved accounts.");
            emit changed();
        }, Qt::QueuedConnection);
    });
}

bool AccountBook::controlPressed() const { return QGuiApplication::keyboardModifiers().testFlag(Qt::ControlModifier); }

void AccountBook::openMailbox(QObject* session, const QString& password, bool useSaved)
{
    auto* account = qobject_cast<AccountController*>(session);
    if (!account || (account != &owner_ && account->parent() != &owner_) ||
        account->accountName().isEmpty() || mailbox_.busy() || mailbox_.authenticated()) return;
    if (useSaved && account->importedPassword_) {
        const auto bytes = account->importedPassword_->bytes();
        mailbox_.open(account->accountName(), QByteArray(reinterpret_cast<const char*>(bytes.data()),
                                                         static_cast<qsizetype>(bytes.size())));
    } else if (!useSaved) mailbox_.open(account->accountName(), password.toUtf8());
}

QString AccountBook::passwordFor(QObject* session) const
{
    const auto* account = qobject_cast<AccountController*>(session);
    if (!account || account->parent() != &owner_ || !account->importedPassword_) return {};
    const auto bytes = account->importedPassword_->bytes();
    return QString::fromUtf8(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
}

QObject* AccountBook::matchAccount(int result) const
{
    if (result < 0 || result >= matches_.size()) return nullptr;
    const auto row = matches_.at(result).toMap();
    auto* account = searchAccounts_.value(row.value("source", -1).toInt()).data();
    if (!account || !account->cached() || account->accountName() != row.value("email").toString() ||
        account->snapshot_->identity != row.value("identity").toULongLong()) return nullptr;
    return account;
}

void AccountBook::copyMatches(const QList<int>& results, bool emails) const
{
    QVariantList sessions;
    QStringList paths;
    for (const int index : results) {
        auto* account = matchAccount(index);
        if (!account) return;
        if (emails) sessions.append(QVariant::fromValue(account));
        else paths.append(matches_.at(index).toMap().value("path").toString());
    }
    if (emails) copyEmails(sessions);
    else if (!paths.isEmpty()) AppClipboard::copy(paths.join(u'\n'));
}

QVariantMap AccountBook::uploadOwners(const QVariantList& sessions) const
{
    QVariantMap labels;
    for (const auto& value : sessions) {
        const auto* account = qobject_cast<AccountController*>(value.value<QObject*>());
        if (!account || account->accountName().isEmpty()) continue;
        const auto id = account->uploadOwnerId();
        if (id) labels.insert(QString::fromLatin1(LinkAccount::key(id)), account->accountName());
    }
    return labels;
}

int AccountBook::uploadAccount(const QVariantMap& destination, const QVariantList& sessions) const
{
    const auto key = destination.value("key").toString().toLatin1();
    const auto email = destination.value("email").toString();
    if (key.isEmpty() && email.isEmpty()) return -1;
    int match = -1;
    bool ambiguous = false;
    for (qsizetype i = 0; i < sessions.size(); ++i) {
        const auto* account = qobject_cast<AccountController*>(sessions.at(i).value<QObject*>());
        if (!account || (account != &owner_ && account->parent() != &owner_)) continue;
        if (!key.isEmpty()) {
            const auto id = account->uploadOwnerId();
            if (!id || LinkAccount::key(id) != key) continue;
            if (account->signedIn_) return static_cast<int>(i);
        } else if (account->accountName().compare(email, Qt::CaseInsensitive) != 0) continue;
        // Two offline matches do not rule out a verified live owner later
        // in the list. Never guess which cached account should sign in.
        if (match >= 0) ambiguous = true;
        else match = static_cast<int>(i);
    }
    return ambiguous ? -1 : match;
}

void AccountBook::copyResolvedUpload(const QString& id, AccountController& account, quint64 node, const QString& link)
{
    AppClipboard::copyPublicLinks(transfers_ ? transfers_->resolvedUploadText(id, link, account.downloadAccount(), node) : link);
}

void AccountBook::requestUploadDeletion(const QVariantMap& destination, const QVariantList& sessions)
{
    if (deletion_) return;
    disconnect(deletionLogin_);
    const auto serial = ++deletionSerial_;
    const auto row = uploadAccount(destination, sessions);
    const auto id = destination.value("id").toString();
    const auto key = destination.value("key").toString().toLatin1();
    const auto node = destination.value("node").toString();
    const auto handle = mega_service::MegaAccountSession::decodePublicHandle(node.toStdString());
    const auto missing = AccountController::tr("The selected item has changed. Refresh and try again.");
    if (row < 0 || !handle || !transfers_ || !transfers_->canDeleteUpload(id, key, node)) {
        emit uploadLinkProblem(missing);
        return;
    }
    auto* a = qobject_cast<AccountController*>(sessions.at(row).value<QObject*>());
    auto work = AppClipboard::beginWork(AccountController::tr("Working with MEGA…"));
    const auto resolve = [this, serial, work, a, key, id, node, handle = *handle, missing] {
        if (serial != deletionSerial_) return;
        disconnect(deletionLogin_);
        work->ownedJob.reset();
        if (work->stop.stop_requested()) return;
        if (!a->canUpload() || !a->identity_ || LinkAccount::key(a->identity_) != key) {
            emit uploadLinkProblem(!a->signedIn_ && !a->message().isEmpty() ? a->message() : missing);
            return;
        }
        a->readUploadLink(handle, work->stop.get_token(),
            [book = QPointer<AccountBook>(this), serial, work, a, key, id, node, missing](auto target, auto) {
                if (!book || book->deletionSerial_ != serial || work->stop.stop_requested()) return;
                if (!target || !book->transfers_ || !book->transfers_->canDeleteUpload(id, key, node) ||
                    LinkAccount::key(a->identity_) != key) {
                    emit book->uploadLinkProblem(missing);
                    return;
                }
                book->deletion_ = PendingDeletion{a, a->identity_, id, node, *target};
                emit book->uploadDeletionReady(a->accountName(), QString::fromStdString(target->name), target->folder);
            }, true);
    };
    if (a->signedIn_) { resolve(); return; }
    if (!a->busy()) {
        if (a->imported()) connectOnDemand(a);
        else if (!a->accountName().isEmpty()) {
            a->restore(a->accountName());
            trackOnDemandSession(a);
        }
        if (a->busy_) work->ownedJob = a->stop_;
    }
    if (!a->busy()) { resolve(); return; }
    deletionLogin_ = connect(a, &AccountController::stateChanged, this, [a, resolve] {
        if (!a->busy()) resolve();
    });
}

void AccountBook::confirmUploadDeletion(bool approved)
{
    const auto pending = std::exchange(deletion_, std::nullopt);
    if (!approved || !pending) return;
    const auto& [a, identity, id, node, target] = *pending;
    const auto key = LinkAccount::key(identity);
    const auto missing = AccountController::tr("The selected item has changed. Refresh and try again.");
    if (!a || !a->canUpload() || a->identity_ != identity || !transfers_ ||
        !transfers_->canDeleteUpload(id, key, node)) {
        emit uploadLinkProblem(missing);
        return;
    }
    const auto work = AppClipboard::beginWork(AccountController::tr("Deleting…"));
    mega_service::DriveSelection selection{identity, target.parent, {{target.handle, target.name, target.folder}}, false};
    if (!a->transferSelection(std::move(selection), nullptr, {}, true,
            [book = QPointer<AccountBook>(this), transfers = transfers_, work, id, key, node,
             identity, handle = target.handle](bool ok, const QString& report) {
                if (ok && transfers) {
                    transfers->invalidateUploadLinks(identity, {handle});
                    transfers->markUploadDeleted(id, key, node);
                }
                if (book && !ok) emit book->uploadLinkProblem(report);
            })) {
        emit uploadLinkProblem(missing);
        return;
    }
    work->ownedJob = a->stop_;
}

void AccountBook::copyUploadLink(const QVariantMap& destination, const QVariantList& sessions)
{
    resolveUploadLink(destination, sessions, {});
}

void AccountBook::resolvePublicBatch(QList<QVariantMap> targets, const QVariantList& sessions,
                                      std::function<void(QHash<QString, QString>)> complete)
{
    // Do not retain naked session pointers across asynchronous account restores.
    struct Batch {
        QList<QVariantMap> pending;
        QList<QPointer<QObject>> accounts;
        QHash<QString, QString> links;
        std::function<void()> next;
    };
    auto batch = std::make_shared<Batch>();
    batch->pending = std::move(targets);
    for (const auto& session : sessions) batch->accounts.append(session.value<QObject*>());
    batch->next = [this, weak = std::weak_ptr<Batch>(batch), complete = std::move(complete)] {
        auto state = weak.lock();
        if (!state) return;
        if (state->pending.isEmpty()) { complete(std::move(state->links)); return; }
        QVariantList live;
        for (const auto& account : state->accounts)
            if (account) live.append(QVariant::fromValue(account.data()));
        const auto target = state->pending.takeFirst();
        resolveUploadLink(target, live, [this, state, id = target.value("id").toString()](QString link) {
            if (!link.isEmpty()) state->links.insert(id, std::move(link));
            const auto serial = linkSerial_;
            QTimer::singleShot(0,this,[this,state,serial] {
                if (serial == linkSerial_) state->next();
            });
        });
    };
    batch->next();
}

void AccountBook::resolveUploadLink(const QVariantMap& destination, const QVariantList& sessions,
                                    std::function<void(QString)> batch)
{
    const auto request = batch ? AppClipboard::pending() :
        AppClipboard::beginRequest(AccountController::tr("Copying public links…"));
    disconnect(linkLogin_);
    const auto serial = ++linkSerial_;
    privateNode_.reset();
    privateResultId_.clear();
    const auto missing = AccountController::tr("No active public links.");
    const auto row = uploadAccount(destination, sessions);
    const auto handle = mega_service::MegaAccountSession::decodePublicHandle(destination.value("node").toString().toStdString());
    const auto key = destination.value("key").toString().toLatin1();
    if (row < 0 || !handle || key.isEmpty()) {
        if (batch) batch({}); else emit uploadLinkProblem(missing);
        return;
    }
    auto* a = qobject_cast<AccountController*>(sessions.at(row).value<QObject*>());
    const auto resolve = [this, serial, request, a, key, node = *handle, missing, batch, id = destination.value("id").toString()] {
        if (serial != linkSerial_) return;
        disconnect(linkLogin_);
        if (request) request->ownedJob.reset();
        if (!batch && !AppClipboard::current(request)) return;
        if (!a->signedIn_ || !a->identity_ || LinkAccount::key(a->identity_) != key || a->shuttingDown_) {
            if (batch) { batch({}); return; }
            emit uploadLinkProblem(!a->signedIn_ && !a->message().isEmpty() ? a->message() : missing);
            return;
        }
        AppClipboard::describe(request, AccountController::tr("Copying public links…"));
        a->readUploadLink(node, request ? request->stop.get_token() : core::StopToken{},
            [book = QPointer<AccountBook>(this), serial, request, a, missing, id, batch](auto target, auto url) {
            if (!book || book->linkSerial_ != serial || (!batch && !AppClipboard::current(request))) return;
            if (batch) {
                if (!target || !target->publicHandle || !url || url->bytes().empty()) { batch({}); return; }
                const auto bytes = url->bytes();
                const auto link = QString::fromUtf8(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
                batch(book->transfers_ ? book->transfers_->resolvedUploadText(
                    id, link, a->downloadAccount(), target->handle) : link);
                return;
            }
            if (target && !target->publicHandle) {
                // A copy must never turn a private node into a public one.
                book->privateOwner_ = a;
                book->privateResultId_ = id;
                book->privateIdentity_ = a->identity_;
                book->privateNode_ = std::move(target);
                emit book->uploadLinkPrivate(QString::fromStdString(book->privateNode_->name));
            } else if (target && url && !url->bytes().empty()) {
                const auto bytes = url->bytes();
                const auto link = QString::fromUtf8(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                book->copyResolvedUpload(id, *a, target->handle, link);
            } else emit book->uploadLinkProblem(missing);
        });
    };
    if (a->signedIn_) { resolve(); return; }
    AppClipboard::describe(request, AccountController::tr("Working with MEGA…"));
    if (!a->busy()) {
        if (a->imported()) connectOnDemand(a);
        else if (!a->accountName().isEmpty()) {
            a->restore(a->accountName());
            trackOnDemandSession(a);
        }
        if (request && a->busy_) request->ownedJob = a->stop_;
    }
    if (!a->busy()) { resolve(); return; }
    linkLogin_ = connect(a, &AccountController::stateChanged, this, [a, resolve] {
        if (!a->busy()) resolve();
    });
}

void AccountBook::confirmUploadLink(bool approved)
{
    const auto target = std::exchange(privateNode_, std::nullopt);
    const auto id = std::exchange(privateResultId_, {});
    auto* a = privateOwner_.data();
    privateOwner_.clear();
    if (!approved || !target) return;
    if (!a || !a->canUpload() || a->identity_ != privateIdentity_) {
        emit uploadLinkProblem(AccountController::tr("This action is unavailable in the current session."));
        return;
    }
    // manageLinks rechecks ownership, parent, filename and link state before export.
    AccountController::LinkJob job{privateIdentity_, mega_service::LinkAction::create, {*target}};
    const auto request = AppClipboard::beginRequest(AccountController::tr("Creating public links…"));
    job.deliverUploadLink = [book = QPointer<AccountBook>(this), serial = ++linkSerial_, a, id,
                             request, identity = privateIdentity_,
                             node = target->handle](const QString& link) {
        // Publication can finish after the user copies a different item.
        if (!book || book->linkSerial_ != serial || !AppClipboard::current(request)) return false;
        if (link.isEmpty() || !a->signedIn_ || a->identity_ != identity) {
            emit book->uploadLinkProblem(link.isEmpty() && !a->message().isEmpty() ? a->message() :
                AccountController::tr("This action is unavailable in the current session."));
            return false;
        }
        book->copyResolvedUpload(id, *a, node, link);
        return true;
    };
    a->start(AccountController::Action::links, {}, {}, {}, {}, {}, {}, std::move(job));
    if (a->busy_) request->ownedJob = a->stop_;
}

void AccountBook::showContents(QObject* session, const QList<int>& results,
                               const QString& uploadNode, bool reselect)
{
    const auto uploaded = mega_service::MegaAccountSession::decodePublicHandle(uploadNode.toStdString());
    if (!uploadNode.isEmpty() && (!uploaded || !results.isEmpty())) {
        emit uploadLocated(false);
        return;
    }
    // Match in native types. JavaScript numbers cannot represent every SDK handle exactly.
    using Key = std::tuple<quint64, QString, QString, bool>;
    std::map<Key, qsizetype> wanted;
    for (const int index : results) {
        if (!session || matchAccount(index) != session) return;
        const auto row = matches_.at(index).toMap();
        wanted.emplace(Key{row.value("sdkId").toULongLong(), row.value("handle").toString(),
                           row.value("path").toString(), row.value("folder").toBool()}, wanted.size());
    }
    // A cached menu can request a refresh, but it never gets an action token.
    // Preserve the exact IDs and paths before invalidating the old model.
    QStringList expectedLinks;
    if (reselect) {
        const bool sameDrive = target_ && target_ == session && target_->signedIn_ &&
            target_->snapshot_ && target_->identity_ && target_->identity_ == target_->snapshot_->identity &&
            (!treeIdentity_ || target_->identity_ == treeIdentity_);
        if (!sameDrive || !selection_.cached || uploaded || !results.isEmpty()) {
            if (target_ && target_ == session) showContents(session);
            emit selectionRefreshed({});
            return;
        }
        for (const auto& item : std::as_const(selection_.indexes)) {
            const auto id = item.isValid() && item.model() == &tree_ ? nodeIdentity(item) : 0;
            // Legacy link-only entries and implied parent folders have no private ID.
            // Never drop a supplied ID or replace a missing file by matching its name.
            const bool folder = item.data(KindRole).toBool();
            const bool legacy = !id && item.data(HandleRole).toString().isEmpty() &&
                                (folder || !item.data(LinkRole).toString().isEmpty());
            if (!item.isValid() || item.model() != &tree_ || (!id && !legacy) ||
                !wanted.emplace(Key{id, {}, item.data(PathRole).toString(), folder}, wanted.size()).second) {
                showContents(session);
                emit selectionRefreshed({});
                return;
            }
            expectedLinks.append(item.data(LinkRole).toString());
        }
    }
    treeStop_.request_stop();
    selection_ = {};
    loadFolders(nullptr);
    tree_.removeRows(0, tree_.rowCount());
    target_.clear();
    treeIdentity_ = 0;
    loading_ = error_ = false;
    auto* account = qobject_cast<AccountController*>(session);
    if (!account || (account != &owner_ && account->parent() != &owner_) ||
        !account->snapshot_ || !account->cacheLocation_.valid() ||
        (uploaded && account->identity_ && account->identity_ != account->snapshot_->identity)) {
        emit driveChanged();
        if (reselect) emit selectionRefreshed({});
        if (uploaded) emit uploadLocated(false);
        return;
    }
    target_ = account;
    if (account->onDemandSession_ && onDemandSessions_.removeAll(account)) onDemandSessions_.append(account);
    treeIdentity_ = account->snapshot_->identity;
    treeStop_ = core::StopSource{};
    loading_ = true;
    emit driveChanged();
    pool_.start([this, uploaded, reselect, expectedLinks = std::move(expectedLinks),
                 wanted = std::move(wanted), location = account->cacheLocation_, stop = treeStop_.get_token()] {
        auto rows = location.find({}, {}, std::numeric_limits<int>::max(), stop);
        if (stop.stop_requested()) return;
        // Detached items have no QObject affinity. Publish the entire tree in one model change.
        auto root = std::make_shared<QStandardItem>();
        QList<QStandardItem*> found(uploaded ? 1 : static_cast<qsizetype>(wanted.size()), nullptr);
        bool ambiguous = false;
        if (rows) {
            QHash<QString, QStandardItem*> folders;
            const QLocale locale;
            QHash<quint64, QStandardItem*> byHandle;
            const auto update = [&](QStandardItem* item, const cache::Match& row) {
                if (uploaded && row.sdkId == *uploaded) {
                    if (found[0]) ambiguous = true;
                    found[0] = item;
                } else if (!wanted.empty()) {
                    auto match = wanted.find(Key{row.sdkId, row.handle, row.path, row.folder});
                    if (reselect && row.sdkId && !std::get<0>(wanted.begin()->first)) {
                        const auto legacy = wanted.find(Key{0, {}, row.path, row.folder});
                        if (legacy != wanted.end()) {
                            if (match != wanted.end()) ambiguous = true;
                            match = legacy;
                        }
                    }
                    if (match != wanted.end()) {
                        auto& target = found[match->second];
                        if (target || (reselect && expectedLinks.at(match->second) != row.link)) ambiguous = true;
                        target = item;
                    }
                }
                item->setData(row.folder, KindRole);
                item->setData(sizeLabel(locale, row.bytes), SizeRole);
                item->setData(row.handle, HandleRole);
                item->setData(row.link, LinkRole);
                item->setData(row.sdkId != 0, RemoteRole);
                item->setData(row.sdkId, SdkRole);
                item->setData(row.parentId, ParentRole);
                item->setData(row.bytes, BytesRole);
            };
            // SDK snapshots are already parent first. Never join distinct folders that have the same name.
            if (rows->isEmpty() || !rows->first().sdkId) std::stable_sort(rows->begin(), rows->end(), [](const auto& a, const auto& b) {
                if (a.folder != b.folder) return a.folder;
                return a.path.compare(b.path, Qt::CaseInsensitive) < 0;
            });
            for (const auto& row : std::as_const(*rows)) {
                if (stop.stop_requested()) return;
                if (row.sdkId) {
                    auto* item = new QStandardItem(row.name);
                    byHandle.value(row.parentId, root.get())->appendRow(item);
                    if (row.folder) byHandle.insert(row.sdkId, item);
                    item->setData(row.path, PathRole);
                    update(item, row);
                    continue;
                }
                const auto names = row.path.split(u'/', Qt::SkipEmptyParts);
                if (names.isEmpty() || names.size() > 256) continue;
                QString path;
                auto* parent = root.get();
                for (qsizetype i = 0; i < names.size(); ++i) {
                    const bool last = i == names.size() - 1;
                    const bool folder = !last || row.folder;
                    path += u'/' + names[i];
                    auto* item = folder ? folders.value(path) : nullptr;
                    if (!item || (last && item->data(SdkRole).isValid())) {
                        item = new QStandardItem(names[i]);
                        parent->appendRow(item);
                        item->setData(path, PathRole);
                        if (folder) folders.insert(path, item);
                        if (!last) {
                            item->setData(true, KindRole);
                            item->setData(sizeLabel(locale, -1), SizeRole);
                            item->setData(qint64{-1}, BytesRole);
                            item->setData(QString{}, HandleRole);
                            item->setData(QString{}, LinkRole);
                            item->setData(false, RemoteRole);
                        }
                    }
                    if (last) update(item, row);
                    parent = item;
                }
            }
            // MegaDoctor's usage table orders the Cloud Drive root by size.
            // Keep nested rows in their original order and unknown sizes last.
            if (root->rowCount() > 1) {
                auto items = root->takeColumn(0);
                std::stable_sort(items.begin(), items.end(), [](const auto* a, const auto* b) {
                    return a->data(BytesRole).toLongLong() > b->data(BytesRole).toLongLong();
                });
                root->appendColumn(items);
            }
        }
        QMetaObject::invokeMethod(this, [this, root, found, ambiguous, uploaded, reselect, stop, ok = rows.has_value()] {
            if (stop.stop_requested()) return;
            loading_ = false;
            error_ = !ok;
            if (target_ && root->rowCount()) tree_.invisibleRootItem()->appendRows(root->takeColumn(0));
            emit driveChanged();
            // Select the whole group once, or nothing if the snapshot changed or is ambiguous.
            if (!target_ || stop.stop_requested()) return;
            if (found.isEmpty() || ambiguous || found.contains(nullptr)) {
                if (reselect) emit selectionRefreshed({});
                if (uploaded) emit uploadLocated(false);
                return;
            }
            QItemSelection selection;
            for (const auto* item : found) selection.select(item->index(), item->index());
            const auto first = found.front()->index();
            driveSelection_.select(selection, QItemSelectionModel::ClearAndSelect);
            driveSelection_.setCurrentIndex(first, QItemSelectionModel::NoUpdate);
            emit revealNode(first);
            if (reselect && !stop.stop_requested()) emit selectionRefreshed(selectNodes(driveSelection_.selectedIndexes()));
            if (uploaded && !stop.stop_requested()) emit uploadLocated(true);
        }, Qt::QueuedConnection);
    });
}

void AccountBook::copyItems(const QModelIndexList& indexes, const QString& field) const
{
    const int role = field == "names" ? Qt::DisplayRole : field == "paths" ? PathRole :
        field == "node" ? HandleRole : field == "link" ? LinkRole : -1;
    if (role < 0 || !target_) return;
    QStringList values;
    for (const auto& index : indexes) {
        if (index.model() != &tree_ || !index.isValid()) return;
        auto text = index.data(role).toString();
        if (role == HandleRole && index.data(RemoteRole).toBool()) {
            const auto handle = mega_service::MegaAccountSession::encodeNodeHandle(nodeIdentity(index));
            if (!handle.empty()) text = QStringLiteral("H:") + QString::fromStdString(handle);
        }
        if (!text.isEmpty()) values.append(text);
    }
    if (!values.isEmpty()) AppClipboard::copy(values.join(u'\n'));
}

void AccountBook::recoverUploads()
{
    auto* q = owner_.queue_;
    if (q->stopping_ || owner_.shuttingDown_) return;
    if (connecting_ && connecting_->busy_ && !connecting_->signedIn_) {
        recoveryTimer_.start(250);
        return;
    }
    if (connecting_) {
        const auto key = connecting_->importId_;
        if (connecting_->signedIn_) {
            attempted_.remove(key);
            retrySeconds_.remove(key);
        } else if (connecting_->loginTimedOut_ && !connecting_->mfaRequired_) {
            // Only a timeout qualifies for automatic retries. Never retry rejected credentials.
            auto& delay = retrySeconds_[key];
            delay = std::clamp(delay * 2, 2, 60);
            QTimer::singleShot(delay * 1000, this, [this, key, session = connecting_] {
                if (!session || session->importId_ != key || !session->loginTimedOut_ ||
                    session->signedIn_ || session->mfaRequired_ || session->busy()) return;
                attempted_.remove(key);
                recoveryTimer_.start(0);
            });
        }
    }
    connecting_.clear();
    auto accounts = owner_.findChildren<AccountController*>(QString(), Qt::FindDirectChildrenOnly);
    accounts.prepend(&owner_);
    QHash<QByteArray, AccountController*> known;
    QHash<quint64, AccountController*> online;
    for (auto* a : accounts) {
        if (a->shuttingDown_ || a->parallelOwner_ || a->queue_ != q) continue;
        if (a->signedIn_ && a->identity_) online.insert(a->identity_, a);
        if (!a->importId_.isEmpty()) known.insert(a->importId_, a);
        if (!a->signedIn_ && a->uploadOwnerId() && !online.contains(a->uploadOwnerId()))
            online.insert(a->uploadOwnerId(), a);
    }
    const auto resolve = [&](quint64 identity, const QByteArray& ref) -> AccountController* {
        auto* a = online.value(identity, known.value(ref));
        if (!a || a->mfaRequired_) return nullptr;
        const auto key = a->importId_;
        if (a->signedIn_) {
            if (a->identity_ != identity) return nullptr;
            if (a->canAppend()) return a;
            if (a->busy()) recoveryTimer_.start(250);
        } else if (a->busy()) recoveryTimer_.start(250);
        else if (!connecting_ && !attempted_.contains(key) && a->imported()) {
            attempted_.insert(key);
            connecting_ = a;
            a->loginTimedOut_ = false;
            connectOnDemand(a);
            recoveryTimer_.start(100);
        }
        return nullptr;
    };
    if (transfers_ && !transfers_->suspended()) {
        for (auto identity : neededDownloads_.keys()) {
            if (!transfers_->waitingForAccount(identity)) {
                neededDownloads_.remove(identity);
                refreshedDownloads_.remove(identity);
                continue;
            }
            QByteArray ref;
            for (auto* a : known) {
                if (a->accountName().compare(neededDownloads_.value(identity), Qt::CaseInsensitive) == 0) {
                    ref = a->importId_;
                    break;
                }
            }
            auto* a = resolve(identity, ref);
            if (!a || refreshedDownloads_.contains(identity)) continue;
            if (a->busy()) { recoveryTimer_.start(250); continue; }
            refreshedDownloads_.insert(identity);
            a->refresh();
        }
    }
    if (q->restoring_ || q->suspended_) return;
    QSet<AccountController*> attached;
    for (auto& job : q->jobs_) {
        const auto& record = *job.record;
        if (!job.detached || job.frozen || !q->reconnect_.contains(record.id)) continue;
        auto* a = resolve(record.identity, record.importId.toLatin1());
        if (!a) continue;
        q->reconnect_.remove(record.id);
        job.account = a;
        job.detached = false;
        ++a->queuedUploads_;
        attached.insert(a);
    }
    if (!attached.empty()) {
        emit q->dataChanged(q->index(0), q->index(q->count() - 1));
        for (auto* a : attached) emit a->stateChanged();
        emit q->changed();
        q->dispatch();
    }
    if (q->allocating() || q->inspecting() || q->stopping_) return;
    for (qsizetype i = 0; i < q->pendingRequests_.size(); ++i) {
        auto r = q->pendingRequests_.at(i);
        QVariantList candidates;
        auto* a = &owner_;
        if (r.automatic) {
            for (const auto& ref : r.candidates) {
                auto* candidate = ref.startsWith('@') ? online.value(ref.mid(1).toULongLong()) : known.value(ref);
                if (candidate) candidates.append(QVariant::fromValue(static_cast<QObject*>(candidate)));
            }
            if (candidates.isEmpty()) continue;
        } else {
            a = resolve(r.identity, r.account);
            if (!a || !a->canAppend() || a->identity_ != r.identity ||
                (r.directory.startsWith('/') && a->cloudRoot_ != r.folder)) continue;
        }
        if (!q->acceptsDraft(r.files)) continue;
        q->pendingRequests_.removeAt(i);
        QScopedValueRollback restore(q->request_, r);
        if (r.simple) a->uploadToFolder(r.files, r.share, r.directory, r.distribute, r.metadata);
        else a->uploadBatch(r.files, candidates, r.automatic, r.part, r.distribute, r.together, r.share,
                            r.only, r.directory, r.metadata, r.checksum, r.removeOriginal, r.removeUploaded, r.createParts, r.verifyParts);
        recoveryTimer_.start(250);
        return;
    }
}

bool AccountBook::connectOnDemand(QObject* session, const QString& pin)
{
    auto* a = qobject_cast<AccountController*>(session);
    if (!a || (a != &owner_ && a->parent() != &owner_) || !a->imported() ||
        a->signedIn_ || a->busy() || (a->mfaRequired_ && pin.trimmed().isEmpty()) || a->shuttingDown_) return false;
    a->signInImported(pin);
    trackOnDemandSession(a);
    return true;
}

// Only logins started by drive actions, destination selection or automatic allocation belong here.
// Manual sign-ins, restored sessions and accounts reused by a plan stay independent.
void AccountBook::trackOnDemandSession(AccountController* a)
{
    if (!a || a->shuttingDown_ || (!a->busy_ && !a->signedIn_)) return;
    a->onDemandSession_ = true;
    onDemandSessions_.removeAll(a);
    onDemandSessions_.append(a);
    if (!trimTimer_.isActive()) trimTimer_.start();
}

void AccountBook::trimOnDemandSessions()
{
    constexpr int keepRecent = 3;
    onDemandSessions_.removeIf([](const auto& a) {
        return !a || !a->onDemandSession_ || a->shuttingDown_ || (!a->busy_ && !a->signedIn_);
    });
    if (onDemandSessions_.size() <= keepRecent) {
        trimTimer_.stop();
        return;
    }
    if (checks_.busy() || accountLinks_.busy() || owner_.queue_->allocating() || owner_.shuttingDown_) return;
    // Retire one older SDK client per tick. Revisit busy clients when their jobs finish.
    for (qsizetype i = 0; i < onDemandSessions_.size() - keepRecent; ++i) {
        auto* a = onDemandSessions_.at(i).data();
        if (a == target_ || a == destination_ || !a->signedIn_ || a->busy() ||
            a->erase_ || a->uploadRecord_ || (transfers_ && transfers_->needsAccount(a->identity_)) ||
            (a->preferences_ && !a->downloadKey().isEmpty() && a->preferences_->downloadAccount() == a->downloadKey()))
            continue;
        onDemandSessions_.removeAt(i);
        a->releaseOnDemandSession();
        break;
    }
}

void AccountBook::setTransferController(TransferController& transfers)
{
    transfers_ = &transfers;
    owner_.downloads_ = transfers.accountDownloads();
    connect(&transfers, &TransferController::accountNeeded, this, [this](quint64 identity, QString email) {
        neededDownloads_.insert(identity, std::move(email));
        recoveryTimer_.start(0);
    });
    connect(&transfers, &TransferController::queueChanged, this, [this] {
        if (!neededDownloads_.isEmpty() && !recoveryTimer_.isActive()) recoveryTimer_.start(0);
    });
    connect(&owner_, &AccountController::driveReady, &transfers, &TransferController::resumeAccount);
}

bool AccountBook::downloadSelection()
{
    if (!transfers_) return false;
    QVector<TransferController::FolderItem> files;
    QSet<quint64> selected;
    for (const auto& index : selection_.indexes) selected.insert(index.data(SdkRole).toULongLong());
    QSet<quint64> visited;
    const auto visit = [&](auto&& recurse, const QModelIndex& item, const QString& prefix, int depth,
                           QSet<QString>& used) -> bool {
        const auto id = item.data(SdkRole).toULongLong();
        const auto parent = item.data(ParentRole).toULongLong();
        if (!id || !parent || depth > 128 || visited.contains(id) || !item.data(RemoteRole).toBool()) return false;
        visited.insert(id);
        const auto name = item.data().toString().toStdString();
        const auto relative = prefix + safeName(name, used);
        const bool folder = item.data(KindRole).toBool();
        const int children = tree_.rowCount(item);
        if (folder && children) {
            QSet<QString> siblings;
            for (int i = 0; i < children; ++i)
                if (!recurse(recurse, tree_.index(i, 0, item), relative + u'/', depth + 1, siblings)) return false;
            return true;
        }
        const qint64 size = folder ? 0 : item.data(BytesRole).toLongLong();
        if (size < 0 || name.empty()) return false;
        if (files.size() >= persistence::TransferStore::maxQueueRows) {
            message_ = tr("The selection exceeds the queue capacity of %1 files.").arg(persistence::TransferStore::maxQueueRows);
            return false;
        }
        const PrivateDownloadItem source{{treeIdentity_, parent, id, size, name, folder}, target_->accountName(), depth};
        files.append({id, relative, depth, source.encode(), depth > 0 || folder});
        return true;
    };
    message_.clear();
    QSet<QString> roots;
    for (const auto& index : selection_.indexes) {
        // Selecting both a folder and one of its descendants queues the descendant only once.
        bool covered = false;
        for (auto ancestor = index.parent(); ancestor.isValid(); ancestor = ancestor.parent()) {
            if (selected.contains(ancestor.data(SdkRole).toULongLong())) { covered = true; break; }
        }
        if (!covered && !visit(visit, index, {}, 0, roots)) {
            if (message_.isEmpty()) message_ = tr("This private download is no longer available.");
            emit changed();
            return false;
        }
    }
    const auto accepted = transfers_->enqueuePrivate(files);
    if (!accepted) message_ = transfers_->message();
    emit changed();
    return accepted;
}

QVariantMap AccountBook::selectNodes(const QModelIndexList& indexes, bool previewCached)
{
    selection_ = {};
    if (!target_ || loading_ || indexes.empty() ||
        indexes.size() > static_cast<qsizetype>(mega_service::DriveSnapshot::maxNodes)) return {};
    // Describe the same selection regardless of login state. Only a verified
    // SDK tree in an idle session can issue a token for the actual operation.
    if (target_->shuttingDown_) return {};
    const bool live = target_->canUpload() && treeIdentity_ && target_->identity_ == treeIdentity_ &&
        std::ranges::all_of(indexes, [](const auto& item) { return item.data(RemoteRole).toBool(); });
    if (!live && (!previewCached || (!target_->imported() && !target_->signedIn_))) return {};
    QStringList names, shared, privateItems;
    QSet<quint64> seen;
    bool siblings = true;
    const auto parent = indexes.first().parent();
    NodeRequest request;
    for (const auto& item : indexes) {
        if (!item.isValid() || item.model() != &tree_) return {};
        const auto id = nodeIdentity(item);
        if (live && (!id || seen.contains(id))) return {};
        if (live) seen.insert(id);
        siblings &= item.parent() == parent &&
                    item.data(ParentRole) == indexes.first().data(ParentRole);
        const auto path = item.data(PathRole).toString();
        names.append(path);
        if (item.data(LinkRole).toString().isEmpty()) privateItems.append(path);
        else shared.append(path);
        request.indexes.append(QPersistentModelIndex(item));
    }
    request.cached = !live;
    if (live) {
        request.token = QUuid::createUuid().toString();
        request.revision = target_->folderRevision();
    }
    selection_ = std::move(request);
    return {{"token", selection_.token}, {"revision", selection_.revision}, {"paths", names}, {"cached", selection_.cached},
            {"shared", shared}, {"privateItems", privateItems}, {"siblings", siblings},
            {"first", indexes.first().data().toString()}, {"folder", indexes.first().data(KindRole).toBool()}};
}

void AccountBook::loadFolders(QObject* destination)
{
    folderStop_.request_stop();
    destination_.clear();
    folders_.clear();
    folderLabels_.clear();
    auto* account = qobject_cast<AccountController*>(destination);
    if (!account || (account != &owner_ && account->parent() != &owner_) ||
        !account->canUpload() || !account->cloudRoot_ || !account->identity_) {
        emit folderChoicesChanged();
        return;
    }
    destination_ = account;
    destinationRevision_ = account->folderRevision();
    folders_.push_back({account->identity_, *account->cloudRoot_, {}});
    folderLabels_.append("/");
    emit folderChoicesChanged();
    if (!account->cacheLocation_.valid() || !account->snapshot_ || account->snapshot_->identity != account->identity_) return;
    folderStop_ = core::StopSource{};
    pool_.start([this, location = account->cacheLocation_, id = account->identity_, stop = folderStop_.get_token()] {
        auto items = location.find({}, {}, std::numeric_limits<int>::max(), stop);
        if (!items || stop.stop_requested()) return;
        QStringList labels;
        std::vector<mega_service::DriveDestination> choices;
        for (const auto& row : std::as_const(*items)) {
            if (stop.stop_requested()) return;
            if (row.folder && row.sdkId && !row.name.isEmpty()) {
                labels.append(row.path);
                choices.push_back({id, row.sdkId, row.name.toStdString()});
            }
        }
        QMetaObject::invokeMethod(this, [this, stop, labels = std::move(labels), choices = std::move(choices)] {
            if (stop.stop_requested() || !destination_ || destinationRevision_ != destination_->folderRevision()) return;
            folderLabels_.append(labels);
            folders_.insert(folders_.end(), choices.begin(), choices.end());
            emit folderChoicesChanged();
        }, Qt::QueuedConnection);
    });
}

bool AccountBook::actOnNodes(const QString& token, const QString& action, const QString& raw,
                             QObject* destination, int folder)
{
    using namespace mega_service;
    if (token.isEmpty() || token != selection_.token || !target_ || !target_->canUpload() ||
        target_->identity_ != treeIdentity_ || selection_.revision != target_->folderRevision() ||
        selection_.indexes.isEmpty()) return false;
    const auto& indexes = selection_.indexes;
    for (const auto& index : indexes) if (!index.isValid() || index.model() != &tree_) return false;
    const auto& first = indexes.first();
    const auto parent = first.data(ParentRole).toULongLong();
    const auto id = first.data(SdkRole).toULongLong();
    if (action == "download") {
        if (!downloadSelection()) return false;
    } else if (action == "rename" || action == "mkdir") {
        const auto name = raw.normalized(QString::NormalizationForm_C);
        const bool rename = action == "rename";
        if (indexes.size() != 1 || !validUploadName(name.toStdString()) ||
            (rename ? first.data().toString() == name : !first.data(KindRole).toBool())) return false;
        AccountController::NodeEdit edit{treeIdentity_, rename ? parent : id, {}, {}, name};
        if (rename) { edit.handle = id; edit.expected = first.data().toString(); }
        target_->start(AccountController::Action::editNode, {}, {}, {}, {}, {}, std::move(edit));
    } else if (action == "create" || action == "revoke" || action == "links") {
        const auto kind = action == "create" ? LinkAction::create : action == "links" ? LinkAction::copy : LinkAction::revoke;
        AccountController::LinkJob job{treeIdentity_, kind, {}};
        for (const auto& index : indexes) {
            const auto link = index.data(LinkRole).toString();
            if ((kind == LinkAction::create) != link.isEmpty()) continue;
            const auto handle = MegaAccountSession::decodePublicHandle(link.toStdString());
            if (!link.isEmpty() && !handle) return false;
            job.targets.push_back({index.data(ParentRole).toULongLong(), index.data(SdkRole).toULongLong(),
                                   index.data().toString().toStdString(), handle});
        }
        if (job.targets.empty()) return false;
        target_->start(AccountController::Action::links, {}, {}, {}, {}, {}, {}, std::move(job));
    } else if (action == "copy" || action == "move" || action == "permanentDelete") {
        DriveSelection batch{treeIdentity_, parent, {}, action == "move"};
        for (const auto& index : indexes) {
            if (index.data(ParentRole).toULongLong() != parent) return false;
            batch.items.push_back({index.data(SdkRole).toULongLong(), index.data().toString().toStdString(),
                                   index.data(KindRole).toBool()});
        }
        const bool permanentDelete = action == "permanentDelete";
        if (!permanentDelete && (!destination_ || destination != destination_ ||
            destinationRevision_ != destination_->folderRevision() ||
            folder < 0 || static_cast<std::size_t>(folder) >= folders_.size())) return false;
        if (!target_->transferSelection(std::move(batch), permanentDelete ? nullptr : destination_.data(),
                                        permanentDelete ? DriveDestination{} : folders_[folder], permanentDelete)) return false;
    } else return false;
    selection_ = {};
    return true;
}

bool AccountBook::openParent(const QModelIndex& item, bool enter)
{
    if (!target_ || !target_->canUpload() || !treeIdentity_ || target_->identity_ != treeIdentity_ ||
        !item.isValid() || item.model() != &tree_ || !item.data(RemoteRole).toBool()) return false;
    AccountController::FolderPath path;
    for (auto current = enter && item.data(KindRole).toBool() ? item : item.parent(); current.isValid(); current = current.parent()) {
        if (!current.data(RemoteRole).toBool() || !current.data(KindRole).toBool()) return false;
        path.push_back({current.data(SdkRole).toULongLong(), current.data(Qt::DisplayRole).toString()});
    }
    std::ranges::reverse(path);
    target_->start(AccountController::Action::browse, {}, {}, {}, std::move(path));
    return true;
}

void AccountBook::cancelSearch()
{
    searchStop_.request_stop();
    searchAccounts_.clear();
    matches_.clear();
    searchStatus_.clear();
    searching_ = false;
    emit searchChanged();
}

void AccountBook::searchFiles(QString query)
{
    cancelSearch();
    query = query.trimmed();
    if (busy_ || query.isEmpty() || query.size() > 128 * 1024) return;
    // Search all pasted public IDs in one pass per account. Do not retain URL keys in worker jobs.
    static const QRegularExpression link(QStringLiteral(
        R"((?<![\w./@:-])(?:https?://)?(?:www\.)?mega\.(?:nz|co\.nz|app|io)/(?:file/|folder/|#F?!)([a-zA-Z0-9_-]{8})(?![a-zA-Z0-9_-]))"),
        QRegularExpression::CaseInsensitiveOption);
    QSet<QByteArray> publicIds;
    auto links = link.globalMatch(query);
    while (links.hasNext()) publicIds.insert(links.next().captured(1).toLatin1());
    if (!publicIds.isEmpty()) query.clear();
    else if (query.size() > 4096) {
        searchStatus_ = tr("No matches");
        emit searchChanged();
        return;
    }
    struct Source {
        cache::Location location;
        QString email;
        quint64 identity;
        int source;
    };
    QList<Source> sources;
    const auto addSource = [&](AccountController* account) {
        if (!account->cached() || !account->cacheLocation_.valid()) return;
        sources.append({account->cacheLocation_, account->accountName(), account->snapshot_->identity,
                        static_cast<int>(searchAccounts_.size())});
        searchAccounts_.append(account);
    };
    addSource(&owner_);
    for (auto* account : owner_.findChildren<AccountController*>(QString(), Qt::FindDirectChildrenOnly))
        addSource(account);
    if (sources.isEmpty()) {
        searchStatus_ = tr("No saved data");
        emit searchChanged();
        return;
    }
    searchStop_ = core::StopSource{};
    searching_ = true;
    searchStatus_ = tr("Searching…");
    emit searchChanged();
    pool_.start([this, sources, query, publicIds, stop = searchStop_.get_token()] {
        [[maybe_unused]] platform::CredentialBatch vaultBatch;
        QVariantList rows;
        QSet<QString> found;
        bool incomplete = false;
        constexpr int limit = 500;
        const QLocale locale;
        for (const auto& source : sources) {
            if (stop.stop_requested() || rows.size() > limit) break;
            auto entries = source.location.find(query, publicIds, limit + 1 - static_cast<int>(rows.size()), stop);
            if (!entries) {
                incomplete = true;
                continue;
            }
            for (const auto& match : *entries) {
                if (!publicIds.isEmpty()) found.insert(match.link);
                rows.append(QVariantMap{{QStringLiteral("email"), source.email},
                    {QStringLiteral("source"), source.source}, {QStringLiteral("identity"), source.identity},
                    {QStringLiteral("publicId"), publicIds.isEmpty() ? QString{} : match.link},
                    {QStringLiteral("sdkId"), match.sdkId}, {QStringLiteral("handle"), match.handle},
                    {QStringLiteral("path"), match.path}, {QStringLiteral("folder"), match.folder},
                    {QStringLiteral("size"), sizeLabel(locale, match.bytes)}});
            }
        }
        if (stop.stop_requested()) return;
        const bool extra = rows.size() > limit;
        if (extra) rows.removeLast();
        QMetaObject::invokeMethod(this, [this, stop, rows, incomplete, extra,
                                          matched = found.size(), count = publicIds.size()] {
            if (stop.stop_requested()) return;
            matches_ = rows;
            searching_ = false;
            searchStatus_ = incomplete ? tr("Some accounts could not be searched.") :
                extra ? tr("Showing the first 500 results") : rows.isEmpty() ? tr("No matches") : QString{};
            if (!extra && !incomplete && count > 1)
                searchStatus_ = QCoreApplication::translate("mb2::desktop::AccountController", "Public links") +
                    u' ' + QLocale{}.toString(matched) + QStringLiteral(" / ") + QLocale{}.toString(count);
            emit searchChanged();
            if (!incomplete) emit searchFinished();
        }, Qt::QueuedConnection);
    });
}

void AccountBook::copyEmails(const QVariantList& sessions) const
{
    QStringList addresses;
    QSet<QString> seen;
    for (const auto& item : sessions) {
        const auto* account = qobject_cast<AccountController*>(item.value<QObject*>());
        if (!account || (account != &owner_ && account->parent() != &owner_)) continue;
        const auto email = account->accountName();
        if (email.isEmpty() || seen.contains(email.toCaseFolded())) continue;
        seen.insert(email.toCaseFolded());
        addresses.append(email);
    }
    if (!addresses.isEmpty()) AppClipboard::copy(addresses.join(u'\n'));
}

QString AccountBook::formatSize(qint64 bytes) const
{
    return sizeLabel(QLocale{}, bytes);
}

QString AccountBook::freeSpace(const QVariantList& sessions) const
{
    QSet<std::uint64_t> seen;
    QSet<QString> emails;
    qint64 total = 0;
    for (const auto& item : sessions) {
        const auto* account = qobject_cast<AccountController*>(item.value<QObject*>());
        if (!account || account->displayedFree() < 0) continue;
        const auto email = account->accountName().toCaseFolded();
        if (email.isEmpty() || emails.contains(email) || (account->identity_ && seen.contains(account->identity_))) continue;
        if (account->displayedFree() > std::numeric_limits<qint64>::max() - total) return {};
        if (account->identity_) seen.insert(account->identity_);
        emails.insert(email);
        total += account->displayedFree();
    }
    if (emails.isEmpty()) return {};
    return formatSize(total) + QStringLiteral("  (%1)").arg(emails.size());
}

void AccountBook::remove(QObject* session)
{
    removeMany({QVariant::fromValue(session)});
}

void AccountBook::removeMany(const QVariantList& sessions)
{
    if (busy_ || sessions.isEmpty()) return;
    QList<QPointer<AccountController>> rows;
    QSet<AccountController*> seen;
    const QSet<QByteArray> known(ids_.cbegin(), ids_.cend());
    QSet<QByteArray> removeIds;
    QList<Entry> stored;
    for (const auto& item : sessions) {
        auto* account = qobject_cast<AccountController*>(item.value<QObject*>());
        // A stale selection must never remove a signed-in account, a running job or another profile.
        if (!account || account->parent() != &owner_ || !account->imported() ||
            account->signedIn() || account->busy() || account->queuedUploads()) return;
        if (seen.contains(account)) continue;
        seen.insert(account);
        rows.append(account);
        if (!account->remembered()) continue;
        if (!known.contains(account->importId_)) return;
        removeIds.insert(account->importId_);
        stored.append(Entry{account->accountName_, account->importedPassword_, account->importId_});
    }
    auto finish = [this, rows](bool ok, const QList<QByteArray>& ids, bool recovered, const doctor::Store& store) {
        busy_ = false;
        if (ok) {
            ids_ = ids;
            store_ = store;
            QVariantList removedRows;
            for (const auto& account : rows) {
                if (!account) continue;
                if (refreshFlags_ && account->remembered())
                    refreshFlags_->remove(QString::fromLatin1(account->importId_));
                removedRows.append(QVariant::fromValue(static_cast<QObject*>(account.data())));
                account->deleteLater();
            }
            cancelSearch();
            emit removed(removedRows);
            if (!recovered) message_ = tr("Could not update the local copy.");
        } else {
            if (!recovered) canSave_ = false;
            message_ = tr("Could not save the accounts. Check the system credential store.");
        }
        emit changed();
    };
    if (stored.isEmpty()) {
        finish(true, ids_, true, store_);
        return;
    }
    busy_ = true;
    emit changed();
    pool_.start([this, stored, removeIds, ids = ids_, store = store_, finish]() mutable {
        [[maybe_unused]] platform::CredentialBatch vaultBatch;
        ids.removeIf([&](const auto& id) { return removeIds.contains(id); });
        QList<Entry> erased;
        bool ok = true;
        for (const auto& entry : stored) {
            if (store.records.remove(entry.id)) continue;
            const auto status = platform::eraseCredential(key(entry.id));
            if (status == CredentialStatus::success) erased.append(entry);
            else if (status != CredentialStatus::notFound) { ok = false; break; }
        }
        ok = ok && store.save(indexPath_, ids);
        bool recovered = true;
        if (ok) {
            for (const auto& entry : stored) {
                if (!cache::Location{QFileInfo(indexPath_).absolutePath(), entry.id}.erase()) recovered = false;
            }
        } else {
            for (const auto& entry : erased)
                if (!storeAccount(entry.id, entry.email, *entry.password)) recovered = false;
        }
        QMetaObject::invokeMethod(this, [finish, ok, ids, recovered, store] {
            finish(ok, ids, recovered, store);
        }, Qt::QueuedConnection);
    });
}
} // namespace mb2::desktop
