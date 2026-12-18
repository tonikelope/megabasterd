#include "account_web.hpp"
#include <QDialog>
#include <QDir>
#include <QPointer>
#include <QResizeEvent>
#include <QTemporaryDir>
#include <QTimer>
#include <QWindow>
#include <windows.h>
#include <wrl.h>
#include <WebView2.h>

namespace mb2::desktop {
namespace {
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

class Browser final : public QDialog {
    QPointer<AccountWeb> owner_;
    QTemporaryDir directory_;
    ComPtr<ICoreWebView2Controller> controller_;
    ComPtr<ICoreWebView2> view_;
    bool download_;
    QString script_;
    QUrl url_;

    void failed()
    {
        if (owner_) emit owner_->unavailable();
        close();
    }
    void bounds()
    {
        if (!controller_) return;
        RECT rect{};
        if (GetClientRect(reinterpret_cast<HWND>(winId()), &rect)) controller_->put_Bounds(rect);
    }
    void resizeEvent(QResizeEvent* event) override
    {
        QDialog::resizeEvent(event);
        bounds();
    }
    void moveEvent(QMoveEvent* event) override
    {
        QDialog::moveEvent(event);
        if (controller_) controller_->NotifyParentWindowPositionChanged();
    }
    bool attach(ICoreWebView2Controller* controller)
    {
        controller_ = controller;
        if (FAILED(controller_->get_CoreWebView2(&view_)) || !view_) return false;
        ComPtr<ICoreWebView2Settings> settings;
        if (FAILED(view_->get_Settings(&settings))) return false;
        settings->put_AreDevToolsEnabled(FALSE);
        settings->put_IsWebMessageEnabled(FALSE);
        settings->put_AreHostObjectsAllowed(FALSE);
        settings->put_AreDefaultContextMenusEnabled(FALSE);
        ComPtr<ICoreWebView2Settings4> privacy;
        if (FAILED(settings.As(&privacy))) return false;
        privacy->put_IsPasswordAutosaveEnabled(FALSE);
        privacy->put_IsGeneralAutofillEnabled(FALSE);
        EventRegistrationToken token{};
        if (FAILED(view_->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                LPWSTR address = nullptr;
                args->get_Uri(&address);
                const bool ok = address && AccountWeb::trusted(QUrl(QString::fromWCharArray(address), QUrl::StrictMode));
                CoTaskMemFree(address);
                return args->put_Cancel(!ok);
            }).Get(), &token))) return false;
        if (FAILED(view_->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                return args->put_Handled(TRUE);
            }).Get(), &token))) return false;
        ComPtr<ICoreWebView2_4> downloads;
        if (FAILED(view_.As(&downloads))) return false;
        if (FAILED(downloads->add_DownloadStarting(Callback<ICoreWebView2DownloadStartingEventHandler>(
            [allowed = download_](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT {
                return allowed ? S_OK : args->put_Cancel(TRUE);
            }).Get(), &token))) return false;
        bounds();
        controller_->put_IsVisible(TRUE);
        const QPointer<Browser> self(this);
        return SUCCEEDED(view_->AddScriptToExecuteOnDocumentCreated(script_.toStdWString().c_str(),
            Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
                [self](HRESULT status, LPCWSTR) -> HRESULT {
                    if (!self) return S_OK;
                    const auto target = self->url_.toString(QUrl::FullyEncoded).toStdWString();
                    self->url_.clear();
                    if (FAILED(status) || FAILED(self->view_->Navigate(target.c_str()))) self->failed();
                    return S_OK;
                }).Get()));
    }
    bool create(ICoreWebView2Environment* environment)
    {
        ComPtr<ICoreWebView2Environment10> env;
        ComPtr<ICoreWebView2ControllerOptions> options;
        if (FAILED(environment->QueryInterface(IID_PPV_ARGS(&env))) ||
            FAILED(env->CreateCoreWebView2ControllerOptions(&options)) ||
            FAILED(options->put_IsInPrivateModeEnabled(TRUE))) return false;
        const QPointer<Browser> self(this);
        return SUCCEEDED(env->CreateCoreWebView2ControllerWithOptions(reinterpret_cast<HWND>(winId()), options.Get(),
            Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [self](HRESULT status, ICoreWebView2Controller* controller) -> HRESULT {
                    if (self && (FAILED(status) || !controller || !self->attach(controller))) self->failed();
                    return S_OK;
                }).Get()));
    }
  public:
    Browser(AccountWeb& owner, const QUrl& url, const QString& script, bool download)
        : owner_(&owner), download_(download), script_(script), url_(url)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(QStringLiteral("MegaBasterd2 / MEGA"));
        setWindowFlag(Qt::WindowMaximizeButtonHint);
        setMinimumSize(500, 360);
        resize(1080, 780);
        connect(&owner, &QObject::destroyed, this, &QDialog::close);
    }
    ~Browser() override
    {
        if (controller_) controller_->Close();
        view_.Reset();
        controller_.Reset();
        if (directory_.isValid()) {
            // The browser may still have caches open for a moment after Close.
            const auto directory = std::make_shared<QTemporaryDir>(std::move(directory_));
            QTimer::singleShot(2500, [directory] { directory->remove(); });
        }
    }
    bool start()
    {
        if (!directory_.isValid()) return false;
        const QPointer<Browser> self(this);
        const auto path = QDir::toNativeSeparators(directory_.path()).toStdWString();
        if (FAILED(CreateCoreWebView2EnvironmentWithOptions(nullptr, path.c_str(), nullptr,
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [self](HRESULT status, ICoreWebView2Environment* env) -> HRESULT {
                    if (self && (FAILED(status) || !env || !self->create(env))) self->failed();
                    return S_OK;
                }).Get()))) return false;
        show();
        return true;
    }
};
}
bool openAccountBrowser(AccountWeb& owner, const QUrl& url, const QString& script, bool download)
{
    auto browser = std::make_unique<Browser>(owner, url, script, download);
    if (!browser->start()) return false;
    browser.release();
    return true;
}
}
