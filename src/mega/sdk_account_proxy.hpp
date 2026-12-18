#pragma once

#include "mega/mega_account.hpp"

namespace mega {
class MegaApi;
class MegaRequestListener;
}

namespace mb2::mega_service::detail {
void applyAccountProxy(mega::MegaApi& sdk, mega::MegaRequestListener& listener, const AccountRoute& route);
}
