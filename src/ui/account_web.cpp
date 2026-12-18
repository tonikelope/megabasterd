#include "account_web.hpp"
#include <QDesktopServices>
#include <QJsonArray>
#include <QJsonDocument>

namespace mb2::desktop {
bool AccountWeb::trusted(const QUrl& url)
{
    if (!url.isValid() || url.scheme() != "https" || url.port(-1) != -1 || !url.userInfo().isEmpty()) return false;
    const auto host = url.host();
    return host == "mega.nz" || host == "mega.io" || host == "mega.app";
}

QString AccountWeb::script(Page page, const QString& email)
{
    // One-way, top-level navigation help. No native bridge and no passwords, codes,
    // cookies, verification URLs or page contents returned to the application.
    const auto parameters = QJsonDocument(QJsonArray{page == PersonalData, email}).toJson(QJsonDocument::Compact);
    return QStringLiteral(R"JS((() => {
        if (window !== window.top || !['https://mega.nz','https://mega.app','https://mega.io'].includes(location.origin)) return;
        const [personalData, email] = )JS") + QString::fromUtf8(parameters) + QStringLiteral(R"JS(;
        const find = s => document.querySelector(s);
        const shown = el => el && el.getClientRects().length && getComputedStyle(el).visibility === 'visible';
        const dismissed = new WeakSet();
        const offers = [
            '.mega-dialog.upgrade-to-pro-dialog button.close-dialog',
            '.mega-dialog.pro-discount button.close.js-close',
            '.mega-dialog.ob-promo-dialog button.close.js-close',
            '.mega-dialog.dc-app-promo-dialog button.close.js-close'
        ].join(',');
        let filled = false, navigated = false;
        const timer = setInterval(() => {
            // Only dismiss known offers. Never click a generic close/confirm button.
            for (const close of document.querySelectorAll(offers)) {
                if (!shown(close) || close.disabled || dismissed.has(close)) continue;
                dismissed.add(close);
                close.click();
                return;
            }
            if (!personalData) return;
            const login = find('input#login-name3');
            if (login && !filled && !login.value) {
                filled = true;
                login.value = email;
                login.dispatchEvent(new Event('input',{bubbles:true}));
                const field = find('input#login-password3');
                if (field) field.focus();
            }
            const button = find('div.personal-data-container button.download-button');
            if (button && button.offsetWidth) {
                clearInterval(timer);
                button.focus();
            } else if (!navigated && find('.fm-new-folder') && !location.pathname.includes('personal-data-container')) {
                navigated = true;
                location.assign('/fm/account/security/personal-data-container');
            }
        }, 400);
        setTimeout(() => clearInterval(timer), 180000);
    })())JS");
}

bool AccountWeb::openPersonalData(const QString& email, bool external)
{
    if (email.isEmpty() || email.size() > 320) return false;
    const QUrl url(QStringLiteral("https://mega.nz/fm/account/security/personal-data-container"));
    if (external) return QDesktopServices::openUrl(url);
    return openAccountBrowser(*this, url, script(PersonalData, email), true);
}
}
