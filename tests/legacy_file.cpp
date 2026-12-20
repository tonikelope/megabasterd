#include "mega/mega_service.hpp"
#include <megaapi.h>
#include <memory>
#include <string>

int main(int argc, char** argv)
{
    if (argc != 3 || std::string(argv[1]).find_first_not_of("0123456789") != std::string::npos) return 1;
    mega::MegaApi api("test", static_cast<const char*>(nullptr), "LegacyFileTest");
    api.changeApiUrl(("http://127.0.0.1:" + std::string(argv[1]) + "/").c_str());
    for (bool scoped : {true, false}) {
        const auto link = std::string("https://mega.nz/") + (scoped ? "#N!" : "#!") +
                          "AbCdEf12!" + "AAAAAAAAAAA7qsLxZMvdFAABAgMEBQYHM6PI-mjG0xs" + (scoped ? "###n=ZyXwVu98" : "");
        if (scoped) {
            // Exercise the same per-file metadata path as New download.
            const int count = std::string(argv[2]) == "available" ? 53 : 1;
            for (int i = 0; i < count; ++i) {
                auto source = link;
                source.replace(source.find("AbCdEf12"), 8, "Test" + std::to_string(1000 + i));
                const auto info = mb2::mega_service::inspectPublicFile("test", source, {}, std::chrono::seconds(5));
                if (info.status != mb2::mega_service::Status::success || info.displayName != "fixture.bin" ||
                    info.bytes != 22) return 5;
            }
        }
        mega::SynchronousRequestListener request;
        api.getPublicNode(link.c_str(), &request);
        request.wait();
        if (request.getError()->getErrorCode() != mega::MegaError::API_OK) return 2;
        std::unique_ptr<mega::MegaNode> file(request.getRequest()->getPublicMegaNode());
        if (!file || file->isForeign() != scoped || file->isPublic() == scoped ||
            !file->getName() || std::string(file->getName()) != "fixture.bin") return 3;
        if (scoped) {
            mega::SynchronousTransferListener transfer;
            api.startDownload(file.get(), "fixture.bin", nullptr, nullptr, false, nullptr,
                              mega::MegaTransfer::COLLISION_CHECK_ALWAYSERROR,
                              mega::MegaTransfer::COLLISION_RESOLUTION_NEW_WITH_N, false, &transfer);
            transfer.wait();
            const auto expected = std::string(argv[2]) == "available" ? mega::MegaError::API_OK :
                                                                     mega::MegaError::API_ENOENT;
            if (transfer.getError()->getErrorCode() != expected) return 4;
        }
    }
}
