#pragma once

#include "public_folder_controller.hpp"

namespace mb2::desktop {

// One batch, on the folder worker. Cache only the complete, unedited trees
// of individual shares. Never store the input URL or the user's selection.
class FolderCache final
{
    using Tree = PublicFolderController::Tree;
public:
    explicit FolderCache(const QString& directory);
    bool available(std::string_view link) const;
    bool read(std::string_view link, Tree& tree, core::StopToken stop) const;
    void write(std::string_view link, const Tree& tree, core::StopToken stop);

private:
    struct Entry { QString path; qint64 bytes; };
    void trim();
    QString directory_;
    QList<Entry> entries_;
    qint64 bytes_ = 0;
};

} // namespace mb2::desktop
