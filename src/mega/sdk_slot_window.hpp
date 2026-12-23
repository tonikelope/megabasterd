#pragma once
#include "mega/transfer_control.hpp"
#include <megaapi.h>
#ifdef MB2_LIVE_SLOT_WINDOW
#include <mega/transfer_activity.h>
#endif

namespace mb2::mega_service::detail {

// Register only the curl meter. The SDK bypasses dispatch limits for this
// observer, including during RAID recovery and the last ranges of a file.
inline void observeDownload(mega::MegaApi& api, const TransferControl& control) {
#ifdef MB2_LIVE_SLOT_WINDOW
    const auto count = control.slotTrace ? control.slotTrace->connections : nullptr;
    if (count) {
        count->store(0);
        api.setTransferSlotWindow(mega::MegaTransfer::TYPE_DOWNLOAD,
            mega::activity::RangeWindow{{}, std::make_shared<mega::activity::Downloads>(count)});
    } else {
        api.setTransferSlotWindow(mega::MegaTransfer::TYPE_DOWNLOAD, {});
    }
#else
    (void)api;
    (void)control;
#endif
}

} // namespace mb2::mega_service::detail
