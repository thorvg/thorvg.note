#include <emscripten.h>
#include <cstdlib>
#include <memory>
#include "browser_files.h"
#include <thornote/path.h>

extern "C" {
bool thornoteRecoveryStart(void*, const char*);
char* thornoteRecoveryAdd(void*, const char*, const char*, const char*, unsigned, bool, const char*, size_t);
void thornoteRecoverySubmit(void*, const char*);
void thornoteFilesWatch();
void thornoteSync(void*);
void thornoteWrite(const char*);
void thornoteRemove(const char*);
bool thornoteConflicted(const char*);
bool thornoteRemoved(const char*);
void thornoteResolveConflict(void*, const char*, bool);
bool thornoteFoldersAvailable();
void thornoteChooseFolder(void*);
bool thornoteLinked(const char*);
bool thornoteLinkedFolder(const char*);
bool thornoteUnsynced(const char*);
void thornoteUnlinkFolder(void*, const char*, bool);
void thornoteOpenFiles(void*);
char* thornoteSavePath(const char*, size_t);
void thornoteExport(const char*, size_t, const char*, size_t);

EMSCRIPTEN_KEEPALIVE bool thornoteRecoveryPrepared(void* callback)
{
    return static_cast<tn::BrowserRecoveryCallbacks*>(callback)->prepare();
}

EMSCRIPTEN_KEEPALIVE bool thornoteRecoveryCommitted(void* callback)
{
    return static_cast<tn::BrowserRecoveryCallbacks*>(callback)->commit();
}

EMSCRIPTEN_KEEPALIVE void thornoteRecoveryDone(void* callback, const char* error)
{
    std::unique_ptr<tn::BrowserRecoveryCallbacks> complete(static_cast<tn::BrowserRecoveryCallbacks*>(callback));
    complete->complete(error ? error : "");
}
}

extern "C" EMSCRIPTEN_KEEPALIVE void thornoteStorageSynced(void* callback, const char* error)
{
    std::unique_ptr<std::function<void(std::string)>> complete(static_cast<std::function<void(std::string)>*>(callback));
    (*complete)(error ? error : "");
}

extern "C" EMSCRIPTEN_KEEPALIVE void thornoteFilesOpened(void* callback, const char* const* paths, const char* error)
{
    std::unique_ptr<std::function<void(const char* const*, const char*)>> complete(static_cast<std::function<void(const char* const*, const char*)>*>(callback));
    (*complete)(paths, error);
}

namespace tn
{
void* browserRecoveryStart(const storage::Path& directory, BrowserRecoveryCallbacks callbacks)
{
    auto pending = std::make_unique<BrowserRecoveryCallbacks>(std::move(callbacks));
    if (!thornoteRecoveryStart(pending.get(), utf8(directory).c_str())) return nullptr;
    return pending.release();
}

std::string browserRecoveryAdd(void* pending, const storage::RecoverySnapshot& snapshot)
{
    auto id = thornoteRecoveryAdd(pending, std::to_string(snapshot.revision).c_str(), snapshot.title.c_str(), utf8(snapshot.originalPath).c_str(), unsigned(snapshot.format.ending), snapshot.format.bom, snapshot.text.data(), snapshot.text.size());
    std::string result = id ? id : "";
    std::free(id);
    return result;
}

void browserRecoverySubmit(void* pending, const std::string& obsolete)
{
    thornoteRecoverySubmit(pending, obsolete.c_str());
}

void browserRestoreFile(storage::RecoverySnapshot& snapshot)
{
    if (snapshot.originalPath.empty()) return;
    auto path = static_cast<char*>(EM_ASM_PTR({
        var renamed = Module['onRestoreFile'] && Module['onRestoreFile'](UTF8ToString($0));
        return renamed ? stringToNewUTF8(renamed) : 0; }, utf8(snapshot.originalPath).c_str()));
    if (!path) return;
    auto previous = snapshot.originalPath.filename();
    snapshot.originalPath = utf8Path(path);
    std::free(path);
    if (snapshot.title == utf8(previous)) snapshot.title = utf8(snapshot.originalPath.filename());
}

namespace
{
std::function<void()> filesChanged;
std::function<bool(const storage::Path&)> fileWriting;
}  // namespace

void browserOpenFiles(std::function<void(const char* const*, const char*)> complete)
{
    thornoteOpenFiles(new std::function<void(const char* const*, const char*)>(std::move(complete)));
}

bool browserFoldersAvailable()
{
    return thornoteFoldersAvailable();
}

void browserChooseFolder(std::function<void(const char* const*, const char*)> complete)
{
    thornoteChooseFolder(new std::function<void(const char* const*, const char*)>(std::move(complete)));
}

bool browserLinked(const storage::Path& path)
{
    return thornoteLinked(utf8(path).c_str());
}

bool browserLinkedFolder(const storage::Path& path)
{
    return thornoteLinkedFolder(utf8(path).c_str());
}

bool browserUnsynced(const storage::Path& path)
{
    return thornoteUnsynced(utf8(path).c_str());
}

void browserUnlinkFolder(const storage::Path& path, bool save, std::function<void(std::string)> complete)
{
    thornoteUnlinkFolder(new std::function<void(std::string)>(std::move(complete)), utf8(path).c_str(), save);
}

void browserFilesChanged(std::function<bool(const storage::Path&)> writing, std::function<void()> changed)
{
    fileWriting = std::move(writing);
    filesChanged = std::move(changed);
    thornoteFilesWatch();
}

void browserSync(std::function<void(std::string)> complete)
{
    thornoteSync(new std::function<void(std::string)>(std::move(complete)));
}

void browserWrite(const storage::Path& path)
{
    thornoteWrite(utf8(path).c_str());
}

void browserRemove(const storage::Path& path)
{
    thornoteRemove(utf8(path).c_str());
}

bool browserConflicted(const storage::Path& path)
{
    return thornoteConflicted(utf8(path).c_str());
}

bool browserRemoved(const storage::Path& path)
{
    return thornoteRemoved(utf8(path).c_str());
}

void browserResolveConflict(const storage::Path& path, bool overwrite, std::function<void(std::string)> complete)
{
    thornoteResolveConflict(new std::function<void(std::string)>(std::move(complete)), utf8(path).c_str(), overwrite);
}

std::string browserSavePath(std::string_view suggested)
{
    auto path = thornoteSavePath(suggested.data(), suggested.size());
    std::string result = path ? path : "";
    std::free(path);
    return result;
}

void browserExport(std::string_view name, std::string_view text, storage::FileFormat format)
{
    std::string bytes;
    if (format.bom) bytes = "\xef\xbb\xbf";
    for (auto ch : text) {
        if (ch == '\n' && format.ending == storage::LineEnding::Crlf) bytes += '\r';
        bytes += ch == '\n' && format.ending == storage::LineEnding::Cr ? '\r' : ch;
    }
    thornoteExport(name.data(), name.size(), bytes.data(), bytes.size());
}
}  // namespace tn

extern "C" EMSCRIPTEN_KEEPALIVE void thornoteFilesChanged()
{
    if (tn::filesChanged) tn::filesChanged();
}

extern "C" EMSCRIPTEN_KEEPALIVE bool thornoteFileWriting(const char* path)
{
    return tn::fileWriting && tn::fileWriting(tn::utf8Path(path));
}
