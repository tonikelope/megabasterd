#include "account_web.hpp"
#include <QLibrary>
#include <QPointer>
#include <bit>
#include <memory>

namespace mb2::desktop {
namespace {
// WebKitGTK 4.1 uses GTK 3 and the GLib main context already dispatched by Qt on
// Linux. Resolve it only on demand so the SDK and the queues work without GTK.
struct Toolkit {
    QLibrary webkit{QStringLiteral("webkit2gtk-4.1"), 0};
    QLibrary gtk{QStringLiteral("gtk-3"), 0};
    using Callback = void (*)();
    using Pointer = void*;
    template<class T> static T load(QLibrary& lib, const char* symbol) {
        return std::bit_cast<T>(lib.resolve(symbol));
    }
    int (*init)(int*, char***) = load<decltype(init)>(gtk, "gtk_init_check");
    Pointer (*window)(int) = load<decltype(window)>(gtk, "gtk_window_new");
    void (*title)(Pointer, const char*) = load<decltype(title)>(gtk, "gtk_window_set_title");
    void (*size)(Pointer, int, int) = load<decltype(size)>(gtk, "gtk_window_set_default_size");
    void (*add)(Pointer, Pointer) = load<decltype(add)>(gtk, "gtk_container_add");
    void (*show)(Pointer) = load<decltype(show)>(gtk, "gtk_widget_show_all");
    void (*destroy)(Pointer) = load<decltype(destroy)>(gtk, "gtk_widget_destroy");
    unsigned long (*on)(Pointer, const char*, Callback, Pointer, Callback, int) =
        load<decltype(on)>(gtk, "g_signal_connect_data");
    void (*unref)(Pointer) = load<decltype(unref)>(gtk, "g_object_unref");
    Pointer (*context)() = load<decltype(context)>(webkit, "webkit_web_context_new_ephemeral");
    Pointer (*view)(Pointer) = load<decltype(view)>(webkit, "webkit_web_view_new_with_context");
    void (*navigate)(Pointer, const char*) = load<decltype(navigate)>(webkit, "webkit_web_view_load_uri");
    Pointer (*action)(Pointer) = load<decltype(action)>(webkit, "webkit_navigation_policy_decision_get_navigation_action");
    Pointer (*request)(Pointer) = load<decltype(request)>(webkit, "webkit_navigation_action_get_request");
    const char* (*uri)(Pointer) = load<decltype(uri)>(webkit, "webkit_uri_request_get_uri");
    void (*deny)(Pointer) = load<decltype(deny)>(webkit, "webkit_policy_decision_ignore");
    void (*cancel)(Pointer) = load<decltype(cancel)>(webkit, "webkit_download_cancel");
    void (*evaluate)(Pointer, const char*, long, const char*, const char*, Pointer, Callback, Pointer) =
        load<decltype(evaluate)>(webkit, "webkit_web_view_evaluate_javascript");
    bool available() const {
        return init && window && title && size && add && show && destroy && on && unref &&
               context && view && navigate && action && request && uri && deny && cancel && evaluate;
    }
};

Toolkit& toolkit()
{
    static Toolkit api;
    return api;
}

int policy(void*, void* decision, int kind, void*)
{
    if (kind == 2) return 0; // response
    auto& api = toolkit();
    if (kind == 0) {
        const auto* uri = api.uri(api.request(api.action(decision)));
        if (uri && AccountWeb::trusted(QUrl(QString::fromUtf8(uri), QUrl::StrictMode))) return 0;
    }
    api.deny(decision);
    return 1;
}

void loaded(void* view, int stage, void* data)
{
    if (stage == 3) // WEBKIT_LOAD_FINISHED
        toolkit().evaluate(view, static_cast<QByteArray*>(data)->constData(), -1, nullptr, nullptr, nullptr, nullptr, nullptr);
}
void release(void* data, void*) { delete static_cast<QByteArray*>(data); }
void prevent(void*, void* file, void*) { toolkit().cancel(file); }
void closed(void*, void* data) { static_cast<QObject*>(data)->deleteLater(); }
}

bool openAccountBrowser(AccountWeb& owner, const QUrl& url, const QString& script, bool download)
{
    auto& api = toolkit();
    if (!api.available() || !api.init(nullptr, nullptr)) return false;
    auto* context = api.context();
    if (!context) return false;
    if (!download) api.on(context, "download-started", std::bit_cast<Toolkit::Callback>(&prevent), nullptr, nullptr, 0);
    auto* view = api.view(context);
    api.unref(context);
    if (!view) return false;
    auto* window = api.window(0);
    auto* lifetime = new QObject(&owner);
    QObject::connect(&owner, &QObject::destroyed, lifetime, [window] { toolkit().destroy(window); });
    api.on(window, "destroy", std::bit_cast<Toolkit::Callback>(&closed), lifetime, nullptr, 0);
    api.on(view, "decide-policy", std::bit_cast<Toolkit::Callback>(&policy), nullptr, nullptr, 0);
    api.on(view, "load-changed", std::bit_cast<Toolkit::Callback>(&loaded), new QByteArray(script.toUtf8()),
           std::bit_cast<Toolkit::Callback>(&release), 0);
    api.title(window, "MegaBasterd2 / MEGA");
    api.size(window, 1080, 780);
    api.add(window, view);
    api.show(window);
    api.navigate(view, url.toEncoded().constData());
    return true;
}
}
