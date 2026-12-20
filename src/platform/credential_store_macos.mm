#include "platform/credential_store_backend.hpp"

#import <Foundation/Foundation.h>
#import <LocalAuthentication/LocalAuthentication.h>
#import <Security/Security.h>

namespace mb2::platform::detail {
namespace {

NSMutableDictionary *queryFor(const std::string &key) {
    LAContext *context = [[LAContext alloc] init];
    context.interactionNotAllowed = YES;
    return [@{
        (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService : [NSString stringWithUTF8String:credentialService],
        (__bridge id)kSecAttrAccount : [NSString stringWithUTF8String:key.c_str()],
#ifdef MB2_LOGIN_KEYCHAIN
        (__bridge id)kSecUseDataProtectionKeychain : @NO,
#else
        (__bridge id)kSecUseDataProtectionKeychain : @YES,
#endif
        (__bridge id)kSecUseAuthenticationContext : context,
    } mutableCopy];
}

CredentialStatus statusFor(OSStatus status) {
    switch (status) {
    case errSecSuccess:
        return CredentialStatus::success;
    case errSecItemNotFound:
        return CredentialStatus::notFound;
    case errSecInteractionNotAllowed:
        return CredentialStatus::locked;
    case errSecAuthFailed:
    case errSecUserCanceled:
        return CredentialStatus::accessDenied;
    default:
        return CredentialStatus::unavailable;
    }
}

} // namespace

CredentialRead readNativeCredential(const std::string &key) {
    @autoreleasepool {
        auto *query = queryFor(key);
        query[(__bridge id)kSecReturnData] = @YES;
        query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
        CFTypeRef result = nullptr;
        const auto status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
        id value = CFBridgingRelease(result);
        if (status != errSecSuccess) {
            return {statusFor(status)};
        }
        if (![value isKindOfClass:[NSData class]]) {
            return {CredentialStatus::unavailable};
        }
        NSData *data = value;
        return copyNativeCredential({static_cast<const std::byte *>(data.bytes), data.length}, itemCapacity(key));
    }
}

CredentialStatus writeNativeCredential(const std::string &key, std::span<const std::byte> bytes) {
    @autoreleasepool {
        auto *query = queryFor(key);
        NSData *data = [[NSData alloc] initWithBytesNoCopy:const_cast<std::byte *>(bytes.data())
                                                    length:bytes.size()
                                              freeWhenDone:NO];
        NSDictionary *changes = @{(__bridge id)kSecValueData : data};
        auto status =
            SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)changes);
        if (status != errSecItemNotFound) {
            return statusFor(status);
        }
        NSMutableDictionary *entry = [query mutableCopy];
        entry[(__bridge id)kSecValueData] = data;
#ifndef MB2_LOGIN_KEYCHAIN
        entry[(__bridge id)kSecAttrAccessible] =
            (__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly;
#endif
        status = SecItemAdd((__bridge CFDictionaryRef)entry, nullptr);
        if (status == errSecDuplicateItem) {
            status =
                SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)changes);
        }
        return statusFor(status);
    }
}

CredentialStatus eraseNativeCredential(const std::string &key) {
    @autoreleasepool {
        return statusFor(SecItemDelete((__bridge CFDictionaryRef)queryFor(key)));
    }
}

} // namespace mb2::platform::detail

namespace mb2::platform {
static bool visitDesktopItems(bool all, std::vector<std::string>* names) {
    @autoreleasepool {
        // Enumerate only our service's metadata. Never fetch passwords for a reset.
        auto *query = detail::queryFor("");
        [query removeObjectForKey:(__bridge id)kSecAttrAccount];
        query[(__bridge id)kSecReturnAttributes] = @YES;
        query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitAll;
        CFTypeRef result = nullptr;
        const auto status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
        id items = CFBridgingRelease(result);
        if (status == errSecItemNotFound) return true;
        if (status != errSecSuccess || ![items isKindOfClass:[NSArray class]]) return false;
        for (NSDictionary *entry in items) {
            NSString *name = entry[(__bridge id)kSecAttrAccount];
            if (![name isKindOfClass:[NSString class]] || !name.UTF8String) return false;
            const std::string key(name.UTF8String);
            if (key.size() != [name lengthOfBytesUsingEncoding:NSUTF8StringEncoding]) continue;
            const auto colon = key.find(':');
            if (colon == std::string::npos || key.size() != colon + 33 ||
                key.find_first_not_of("0123456789abcdef", colon + 1) != std::string::npos) continue;
            if (names) { names->emplace_back(key); continue; }
            if (!all && !key.starts_with("session:") && !key.starts_with("account:") &&
                !key.starts_with("cache:")) continue;
            const auto erased = detail::eraseNativeCredential(key);
            if (erased != CredentialStatus::success && erased != CredentialStatus::notFound) return false;
        }
        return true;
    }
}
bool detail::profileItemNames(std::vector<std::string>& names) {
    return visitDesktopItems(true, &names);
}

bool resetDesktopCredentials(bool all) {
    return visitDesktopItems(all, nullptr);
}
} // namespace mb2::platform
