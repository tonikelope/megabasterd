#pragma once
#include <QObject>
#include <QUrl>

namespace mb2::desktop {
class AccountWeb final : public QObject {
    Q_OBJECT
  public:
    enum Page { PersonalData, Browse };
    static bool trusted(const QUrl&);
    static QString script(Page page, const QString& email = {});
    Q_INVOKABLE bool openPersonalData(const QString& email, bool external);
  signals:
    void unavailable();
};
bool openAccountBrowser(AccountWeb& controller, const QUrl& target, const QString& script, bool download);
}
