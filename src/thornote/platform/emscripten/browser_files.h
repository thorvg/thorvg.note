#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <storage/storage.h>

namespace tn
{
void browserOpenFiles(std::function<void(const char* const*, const char*)> complete);
// Whether the page can link a disk folder, whose files it mirrors and writes back when storage syncs.
bool browserFoldersAvailable();
void browserChooseFolder(std::function<void(const char* const*, const char*)> complete);
// Whether the path is a linked disk file or folder, or lies inside a linked folder.
bool browserLinked(const storage::Path&);
bool browserLinkedFolder(const storage::Path&);
bool browserUnsynced(const storage::Path&);
void browserUnlinkFolder(const storage::Path&, bool save, std::function<void(std::string)> complete);
// Starts watching linked disk files; changed runs when their changes reach the mirrors.
// A file that writing reports as being saved is left alone; the save then meets its disk change as a conflict.
void browserFilesChanged(std::function<bool(const storage::Path&)> writing, std::function<void()> changed);
void browserSync(std::function<void(std::string)> complete);
void browserWrite(const storage::Path&);
void browserRemove(const storage::Path&);
// Whether a save found the linked disk file changed since the page last read it.
bool browserConflicted(const storage::Path&);
// Whether a linked folder note was removed from disk.
bool browserRemoved(const storage::Path&);
// Settles a conflicted linked file: the next sync writes over the disk file, or the disk file replaces the mirror now.
// A file removed from disk leaves the mirror instead of being replaced.
void browserResolveConflict(const storage::Path&, bool overwrite, std::function<void(std::string)> complete);
std::string browserSavePath(std::string_view suggested);
void browserRestoreFile(storage::RecoverySnapshot& snapshot);
void browserExport(std::string_view name, std::string_view text, storage::FileFormat format);

struct BrowserRecoveryCallbacks
{
    std::function<bool()> prepare, commit;
    std::function<void(std::string)> complete;
};
void* browserRecoveryStart(const storage::Path&, BrowserRecoveryCallbacks);
std::string browserRecoveryAdd(void*, const storage::RecoverySnapshot&);
void browserRecoverySubmit(void*, const std::string& obsolete);
}  // namespace tn
