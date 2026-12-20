#include "platform/credential_store_backend.hpp"

#include <libsecret/secret.h>

#include <memory>
#include <utility>

namespace mb2::platform::detail {
namespace {

const SecretSchema schema = [] {
    SecretSchema result{};
    result.name = credentialService;
    result.flags = SECRET_SCHEMA_NONE;
    result.attributes[0] = {"key", SECRET_SCHEMA_ATTRIBUTE_STRING};
    return result;
}();

struct UnrefObject {
    void operator()(gpointer object) const noexcept { g_object_unref(object); }
};

struct UnrefItems {
    void operator()(GList *items) const noexcept { g_list_free_full(items, g_object_unref); }
};

using Service = std::unique_ptr<SecretService, UnrefObject>;
using Collection = std::unique_ptr<SecretCollection, UnrefObject>;
using Attributes = std::unique_ptr<GHashTable, decltype(&g_hash_table_unref)>;
using Value = std::unique_ptr<SecretValue, decltype(&secret_value_unref)>;
using Items = std::unique_ptr<GList, UnrefItems>;

CredentialStatus takeError(GError *error) {
    const std::unique_ptr<GError, decltype(&g_error_free)> owner(error, &g_error_free);
    if (g_error_matches(error, SECRET_ERROR, SECRET_ERROR_IS_LOCKED)) {
        return CredentialStatus::locked;
    }
    if (g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED) ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED)) {
        return CredentialStatus::accessDenied;
    }
    if (g_error_matches(error, SECRET_ERROR, SECRET_ERROR_NO_SUCH_OBJECT)) {
        return CredentialStatus::notFound;
    }
    return CredentialStatus::unavailable;
}

struct Vault {
    CredentialStatus status;
    Service service{};
    Collection collection{};
};

Vault connectVault() {
    GError *error = nullptr;
    Service service(secret_service_open_sync(SECRET_TYPE_SERVICE, "org.freedesktop.secrets",
                                             SECRET_SERVICE_OPEN_SESSION, nullptr, &error));
    if (!service) {
        return {takeError(error)};
    }

    Collection collection(secret_collection_for_alias_sync(
        service.get(), SECRET_COLLECTION_DEFAULT, SECRET_COLLECTION_NONE, nullptr, &error));
    if (!collection) {
        const auto status = takeError(error);
        return {status == CredentialStatus::notFound ? CredentialStatus::unavailable : status};
    }
    if (secret_collection_get_locked(collection.get())) {
        return {CredentialStatus::locked};
    }
    return {CredentialStatus::success, std::move(service), std::move(collection)};
}

// libsecret negotiates a session for each service object. A large import
// should negotiate once per worker, never once per account.
thread_local unsigned batchDepth = 0;
thread_local std::shared_ptr<Vault> batchVault;

std::shared_ptr<Vault> openVault() {
    if (batchVault) return batchVault;
    auto vault = std::make_shared<Vault>(connectVault());
    if (batchDepth && vault->status == CredentialStatus::success) batchVault = vault;
    return vault;
}

Attributes keyAttributes(const std::string &key) {
    return Attributes(
        secret_attributes_build(&schema, "key", key.c_str(), static_cast<const char *>(nullptr)),
        &g_hash_table_unref);
}

struct Entry {
    CredentialStatus status;
    Items items{};
};

Entry findEntry(SecretCollection *collection, const std::string &key, SecretSearchFlags flags) {
    const auto attributes = keyAttributes(key);
    GError *error = nullptr;
    Items items(secret_collection_search_sync(collection, &schema, attributes.get(), flags, nullptr,
                                              &error));
    if (error) {
        return {takeError(error)};
    }
    if (!items) {
        return {CredentialStatus::notFound};
    }
    if (items->next) {
        return {CredentialStatus::unavailable};
    }
    if (secret_item_get_locked(SECRET_ITEM(items->data))) {
        return {CredentialStatus::locked};
    }
    return {CredentialStatus::success, std::move(items)};
}

} // namespace

CredentialRead readNativeCredential(const std::string &key) {
    const auto vault = openVault();
    if (vault->status != CredentialStatus::success) {
        return {vault->status};
    }
    const auto entry =
        findEntry(vault->collection.get(), key,
                  static_cast<SecretSearchFlags>(SECRET_SEARCH_ALL | SECRET_SEARCH_LOAD_SECRETS));
    if (entry.status != CredentialStatus::success) {
        return {entry.status};
    }
    const Value value(secret_item_get_secret(SECRET_ITEM(entry.items->data)), &secret_value_unref);
    if (!value) {
        return {CredentialStatus::unavailable};
    }
    gsize length = 0;
    const auto *bytes = secret_value_get(value.get(), &length);
    if (!bytes) {
        return {CredentialStatus::unavailable};
    }
    return copyNativeCredential({reinterpret_cast<const std::byte *>(bytes), length}, itemCapacity(key));
}

CredentialStatus writeNativeCredential(const std::string &key, std::span<const std::byte> bytes) {
    const auto vault = openVault();
    if (vault->status != CredentialStatus::success) {
        return vault->status;
    }
    const auto attributes = keyAttributes(key);
    const Value value(secret_value_new(reinterpret_cast<const char *>(bytes.data()),
                                       static_cast<gssize>(bytes.size()),
                                       "application/octet-stream"),
                      &secret_value_unref);
    GError *error = nullptr;
    const std::unique_ptr<SecretItem, UnrefObject> entry(
        secret_item_create_sync(vault->collection.get(), &schema, attributes.get(), "MegaBasterd 2",
                                value.get(), SECRET_ITEM_CREATE_REPLACE, nullptr, &error));
    return entry ? CredentialStatus::success : takeError(error);
}

CredentialStatus eraseNativeCredential(const std::string &key) {
    const auto vault = openVault();
    if (vault->status != CredentialStatus::success) {
        return vault->status;
    }
    const auto entry = findEntry(vault->collection.get(), key, SECRET_SEARCH_ALL);
    if (entry.status != CredentialStatus::success) {
        return entry.status;
    }
    GError *error = nullptr;
    return secret_item_delete_sync(SECRET_ITEM(entry.items->data), nullptr, &error)
               ? CredentialStatus::success
               : takeError(error);
}

} // namespace mb2::platform::detail

namespace mb2::platform {
static bool visitDesktopItems(bool all, std::vector<std::string>* names) {
    // Limit the lookup to the application's Secret Service schema. Never load secret values.
    const auto vault = detail::openVault();
    if (vault->status != CredentialStatus::success) return false;
    const detail::Attributes filter(secret_attributes_build(&detail::schema, static_cast<const char*>(nullptr)),
                                    &g_hash_table_unref);
    if (!filter) return false;
    GError* error = nullptr;
    detail::Items items(secret_collection_search_sync(vault->collection.get(), &detail::schema, filter.get(),
                                                       SECRET_SEARCH_ALL, nullptr, &error));
    if (error) { g_error_free(error); return false; }
    for (auto* item = items.get(); item; item = item->next) {
        const detail::Attributes attributes(secret_item_get_attributes(SECRET_ITEM(item->data)), &g_hash_table_unref);
        if (!attributes) return false;
        const auto* key = static_cast<const char*>(g_hash_table_lookup(attributes.get(), "key"));
        const auto* service = static_cast<const char*>(g_hash_table_lookup(attributes.get(), "xdg:schema"));
        if (!service || std::string_view(service) != detail::credentialService || !key) continue;
        const std::string_view name(key);
        if (names) { names->emplace_back(name); continue; }
        if (!all && !name.starts_with("session:") && !name.starts_with("account:") && !name.starts_with("cache:")) continue;
        if (!secret_item_delete_sync(SECRET_ITEM(item->data), nullptr, &error)) {
            if (error) g_error_free(error);
            return false;
        }
    }
    return true;
}

CredentialBatch::CredentialBatch() noexcept { ++detail::batchDepth; }
CredentialBatch::~CredentialBatch() {
    if (--detail::batchDepth == 0) detail::batchVault.reset();
}
bool detail::profileItemNames(std::vector<std::string>& names) {
    return visitDesktopItems(true, &names);
}

bool resetDesktopCredentials(bool all) {
    return visitDesktopItems(all, nullptr);
}
} // namespace mb2::platform
