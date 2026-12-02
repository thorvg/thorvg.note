#pragma once

#include <ui/ui.h>
#include <storage/storage.h>
#include <thornote/preferences/layout.h>
#include "session.h"
#include "widgets.h"

namespace tn
{

struct DocumentTab
{
    DocumentTab(uint64_t id, std::string title) :
        id(id), title(std::move(title)), editor(document) {}
    bool dirty() const;
    bool busy() const { return loading || saving; }
    // Drafts use the first line; named files keep their filename unless a note view requests content.
    std::string displayTitle(bool preferContent = false) const;
    std::string label(bool preferContent = false) const;
    bool in(Layout layout) const { return layouts >> size_t(layout) & 1; }
    uint64_t id;
    std::string title;
    tn::Document document;
    ui::TextEditor editor;
    DocumentWidgets widgets;
    // Distinct non-ASCII codepoints seen in the document, and the state they were collected for.
    std::vector<uint32_t> codepoints;
    uint64_t fontRevision = uint64_t(-1);
    ui::FontId preparedFont = 0;
    storage::Path path;
    // The destination of a save until both the write and persistence finish.
    storage::Path target;
    storage::FileFormat format, savedFormat;
    storage::DiskStamp stamp;
    std::string savedText;
    bool loading = false, saving = false, uncertain = false, configured = false, persistenceFailed = false;
    // A save found the file changed on disk; overwrite() or reload() settles it.
    bool conflicted = false;
    // The file left the disk while the document kept changes; a save asks before writing it again.
    bool removed = false;
    // Layouts holding the document, one bit each.
    uint8_t layouts = 0;
    mutable uint64_t checkedRevision = uint64_t(-1);
    mutable bool textChanged = false;
    struct ViewRestore
    {
        size_t anchor, caret;
        float x;
        double y;
    };
    std::optional<ViewRestore> restoreView;
};

// The application owns documents and save state. The file worker receives owned snapshots.
// Layouts share the documents; each shows those it holds and selects among them.
class Workspace
{
public:
    explicit Workspace(std::function<void()> wake = {}) :
        files(std::move(wake)) {}
    // Created, opened and selected documents join the shown layout.
    DocumentTab& create();
    uint64_t open(const storage::Path&, bool allowMissing = true);
    // A record without layouts joins the shown one.
    void restore(SessionDocument);
    bool save(uint64_t id);
    // A conflicted file the document leaves is reloaded from disk once the new file is written.
    bool saveAs(uint64_t id, const storage::Path&);
    // Saves over the file as it is on disk now, replacing changes made elsewhere.
    bool overwrite(uint64_t id);
    // Replaces the document with its file on disk, discarding unsaved changes.
    bool reload(uint64_t id);
    // Reloads the documents without unsaved changes whose files changed on disk; an edit made meanwhile is kept.
    void refresh();
    // Writes a copy of the document to another file; the tab stays on its own file.
    bool saveCopy(uint64_t id, const storage::Path&);
    bool rename(uint64_t id, const storage::Path& filename);
    // Moves the saved file into another folder; the tab follows it.
    bool move(uint64_t id, const storage::Path& directory);
    bool remove(uint64_t id);
    // Leaves the shown layout; a document no other layout holds closes, discarding changes only when asked.
    bool close(uint64_t id, bool discard = false);
    void select(uint64_t id);
    // Shows the documents of a layout with the one it selected last.
    void show(Layout);
    Layout shown() const { return layout; }
    uint64_t selection(Layout value) const { return value == layout ? selected : selections[size_t(value)]; }
    DocumentTab* find(uint64_t id) const;
    DocumentTab* active() const { return find(selected); }
    const std::vector<std::unique_ptr<DocumentTab>>& documents() const { return tabs; }
    size_t poll() { return files.poll(); }
    bool busy() const;
    // Whether a save in flight writes the file; its checks do not cover a replacement made meanwhile.
    bool writing(const storage::Path&) const;
    std::string error, message;
    std::function<void(const storage::Path&, bool saved)> fileAccessed;
    // Name each file a save, move or deletion changes, right before the persist that carries it.
    std::function<void(const storage::Path&)> fileWritten;
    std::function<void(const storage::Path&)> fileRemoved;
    // A backend can defer save completion until its durable storage has synchronized.
    // Besides that storage, its failure covers only the files named since the previous persist.
    std::function<void(std::function<void(std::string)>)> persist;
    // Whether a persist left the file in conflict with its copy elsewhere, even one that reported no failure.
    std::function<bool(const storage::Path&)> conflicted;
    // Prepares a conflicted file for overwrite() or reload(), then reports any failure.
    std::function<void(const storage::Path&, bool overwrite, std::function<void(std::string)>)> resolve;
    // Deleted files go to the trash; false removes them permanently.
    bool useTrash = true;
    // Where remove() put the last file it deleted; empty when the file was removed permanently.
    storage::Path trashed;

private:
    void write(uint64_t id, const storage::Path&, storage::DiskStamp, std::string, storage::FileFormat);
    // Writes over whatever the path holds when the write starts.
    void replace(uint64_t id, const storage::Path&);
    void load(uint64_t id);
    // Renames the file to target within its folder, or moves it into the target folder.
    bool relocate(uint64_t id, const storage::Path& target, bool rename);
    // Moves the selection off the document to the nearest one of the shown layout.
    void deselect(uint64_t id);
    void erase(uint64_t id);
    std::vector<std::unique_ptr<DocumentTab>> tabs;
    uint64_t nextId = 1, selected = 0, pendingSelection = 0;
    Layout layout = Layout::Memo;
    std::array<uint64_t, layoutCount> selections{};  // Of the hidden layouts.
    // Join the worker before destroying its documents.
    storage::FileService files;
};

}  // namespace tn
