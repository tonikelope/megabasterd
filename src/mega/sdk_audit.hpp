#pragma once
#include "core/network_audit.hpp"
#include <megaapi.h>

namespace mb2::audit {
inline struct Requests final : mega::MegaRequestListener {
    void onRequestStart(mega::MegaApi*, mega::MegaRequest* r) override {
        if (r) event(Service::sdk, r->getType());
    }
    void onRequestFinish(mega::MegaApi*, mega::MegaRequest* r, mega::MegaError* error) override {
        if (r) event(Service::sdk, r->getType(), error ? error->getErrorCode() : -1, true);
    }
} requests;
}
