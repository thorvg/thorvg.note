#include "workspace.h"
#include <thornote/platform/display_text.h>
#include <algorithm>

namespace tn
{
namespace
{
constexpr size_t fileLimit = 16 * 1024 * 1024;
storage::Path key(const storage::Path& path)
{
    std::error_code error;
    auto absolute = std::filesystem::absolute(path, error);
    if (error) return path;
    auto canonical = std::filesystem::weakly_canonical(absolute, error);
    return error ? absolute.lexically_normal() : canonical;
}
}  // namespace

bool DocumentTab::dirty() const
{
    if (checkedRevision != document.revision()) {
        checkedRevision = document.revision();
        textChanged = document.text() != savedText;
    }
    return uncertain || persistenceFailed || textChanged || format.ending != savedFormat.ending || format.bom != savedFormat.bom;
}

std::string DocumentTab::displayTitle(bool preferContent) const
{
    if (!preferContent && !path.empty()) return title;
    auto first = std::string_view(document.text());
    first = first.substr(0, first.find('\n'));
    auto start = first.find_first_not_of("# \t");
    if (start == std::string_view::npos) return title;
    first.remove_prefix(start);
    auto length = std::min(first.size(), size_t(160));
    while (length < first.size() && length && (uint8_t(first[length]) & 0xc0) == 0x80)
        --length;
    return std::string(first.substr(0, length));
}

std::string DocumentTab::label(bool preferContent) const
{
    return displayTitle(preferContent) + (loading ? " ..." : dirty() ? " *"
                                                                     : "");
}

DocumentTab& Workspace::create()
{
    auto id = nextId++;
    std::string title;
    for (unsigned number = 1; title.empty(); ++number) {
        title = "Untitled " + std::to_string(number);
        if (std::any_of(tabs.begin(), tabs.end(), [&](const auto& tab) { return tab->title == title; })) title.clear();
    }
    tabs.push_back(std::make_unique<DocumentTab>(id, std::move(title)));
    tabs.back()->layouts = 1 << size_t(layout);
    selected = id;
    pendingSelection = 0;
    return *tabs.back();
}

DocumentTab* Workspace::find(uint64_t id) const
{
    for (const auto& tab : tabs)
        if (tab->id == id) return tab.get();
    return nullptr;
}

void Workspace::select(uint64_t id)
{
    auto tab = find(id);
    if (!tab) return;
    tab->layouts |= 1 << size_t(layout);
    auto current = active();
    pendingSelection = tab->loading && current && !current->loading ? id : 0;
    if (!pendingSelection) selected = id;
}

void Workspace::show(Layout next)
{
    if (next == layout) return;
    selections[size_t(layout)] = pendingSelection ? pendingSelection : selected;
    layout = next;
    pendingSelection = 0;
    auto tab = find(selections[size_t(next)]);
    selected = tab && tab->in(next) ? tab->id : 0;
    // The selected document closed while hidden, so the latest one of the layout follows.
    for (auto other = tabs.rbegin(); !selected && other != tabs.rend(); ++other)
        if ((*other)->in(next)) selected = (*other)->id;
}

bool Workspace::busy() const
{
    return std::any_of(tabs.begin(), tabs.end(), [](const auto& tab) { return tab->busy(); });
}

bool Workspace::writing(const storage::Path& path) const
{
    return std::any_of(tabs.begin(), tabs.end(), [&](const auto& tab) { return !tab->target.empty() && tab->target == key(path); });
}

uint64_t Workspace::open(const storage::Path& path, bool allowMissing)
{
    auto destination = key(path);
    for (const auto& tab : tabs) {
        if (!tab->path.empty() && key(tab->path) == destination) {
            select(tab->id);
            if (!tab->loading && tab->stamp.exists() && fileAccessed) fileAccessed(key(tab->path), false);
            return tab->id;
        }
    }
    auto previous = selected;
    auto& tab = create();
    tab.path = destination;
    tab.title = displayName(path);
    tab.loading = true;
    auto id = tab.id;
    if (previous) selected = previous;
    select(id);
    error.clear();
    files.open(destination, {allowMissing, fileLimit}, [this, id](storage::Result<storage::LoadedFile> result) {
        auto tab = find(id);
        if (!tab) return;
        if (!result) {
            error = "Open failed: " + tab->title + ": " + result.error.message;
            erase(id);
            return;
        }
        if (!tab->document.text(result.value.text)) {
            error = "Open failed: " + tab->title;
            erase(id);
            return;
        }
        tab->path = std::move(result.value.path);
        tab->format = tab->savedFormat = result.value.format;
        tab->stamp = std::move(result.value.stamp);
        tab->savedText = tab->document.text();
        tab->checkedRevision = uint64_t(-1);
        tab->loading = false;
        if (pendingSelection == id) select(id);
        message = "Opened " + tab->title;
        if (tab->stamp.exists() && fileAccessed) fileAccessed(key(tab->path), false);
    });
    return id;
}

void Workspace::restore(SessionDocument state)
{
    if (find(state.id)) return;
    auto restored = std::make_unique<DocumentTab>(state.id, composedText(state.content.title));
    auto& tab = *restored;
    if (!state.content.originalPath.empty()) tab.path = key(state.content.originalPath);
    if (!tab.document.text(state.content.text)) return;
    tab.format = state.content.format;
    tab.layouts = state.layouts ? state.layouts : 1 << size_t(layout);
    tab.restoreView = DocumentTab::ViewRestore{state.anchor, state.caret, state.scrollX, state.scrollY};
    nextId = std::max(nextId, state.id + 1);
    if (tab.in(layout)) selected = tab.id;
    tabs.push_back(std::move(restored));
    if (tab.path.empty()) return;
    tab.loading = true;
    auto id = tab.id;
    files.open(tab.path, {true, fileLimit}, [this, id, state = std::move(state)](storage::Result<storage::LoadedFile> loaded) {
        auto tab = find(id);
        if (!tab) return;
        tab->loading = false;
        if (!loaded) {
            tab->uncertain = true;
            error = "Recovered buffer; original file is unavailable. Use Save As: " + displayPath(tab->path);
            return;
        }
        auto& file = loaded.value;
        tab->path = std::move(file.path);
        tab->stamp = file.stamp;
        tn::Document baseline;
        if (!baseline.text(file.text)) {
            tab->uncertain = true;
            return;
        }
        tab->savedText = baseline.text();
        tab->savedFormat = file.format;
        tab->checkedRevision = uint64_t(-1);
        if (!state.dirty && file.stamp.exists()) {
            // Clean tabs follow current disk contents; local edits keep their recovery buffer.
            if (!tab->document.text(file.text)) {
                tab->uncertain = true;
                return;
            }
            tab->format = file.format;
        } else {
            bool sameBase = state.hadFile == file.stamp.exists() && (!state.hadFile || state.diskDigest == file.stamp.digest());
            bool alreadySaved = file.stamp.exists() && tab->savedText == tab->document.text() && file.format.ending == tab->format.ending && file.format.bom == tab->format.bom;
            if (!file.stamp.exists() && (state.hadFile || state.uncertain)) tab->removed = true;
            else if (!alreadySaved && !sameBase && file.stamp.exists()) {
                tab->stamp = {};
                tab->conflicted = true;
            } else tab->uncertain = !alreadySaved && (state.uncertain || !sameBase);
            if (tab->uncertain) error = "Recovered unsaved changes; the original file changed. Use Save As: " + displayPath(tab->path);
            else if (tab->removed) error = "Recovered buffer; the original file was removed: " + displayPath(tab->path);
        }
    });
}

void Workspace::write(uint64_t id, const storage::Path& path, storage::DiskStamp expected, std::string text, storage::FileFormat format)
{
    auto snapshot = std::make_shared<std::string>(std::move(text));
    find(id)->target = key(path);
    files.save(path, *snapshot, {format, std::move(expected), fileLimit},
               [this, id, path = path, snapshot, format](storage::SaveResult result) {
                   auto tab = find(id);
                   if (!tab) return;
                   if (!result) {
                       tab->target.clear();
                       tab->saving = false;
                       if (result.state == storage::SaveState::CommittedDurabilityUnknown) {
                           tab->uncertain = true;
                           error = "Save may have completed. Reopen the file before retrying: " + result.error.message;
                       } else error = "Save failed: " + displayPath(path) + ": " + result.error.message;
                       tab->conflicted = result.error.code == storage::ErrorCode::Conflict;
                       std::error_code missing;
                       if (tab->conflicted) tab->removed = !std::filesystem::exists(path, missing);
                       return;
                   }
                   auto previous = std::exchange(tab->path, key(path));
                   tab->title = displayName(path);
                   tab->stamp = std::move(result.stamp);
                   if (fileWritten) fileWritten(tab->path);
                   if (previous != tab->path && conflicted && resolve && conflicted(previous)) resolve(previous, false, [](const std::string&) {});
                   auto complete = [this, id, snapshot, format](const std::string& failure) {
                       auto tab = find(id);
                       if (!tab) return;
                       tab->target.clear();
                       tab->saving = false;
                       tab->conflicted = conflicted && conflicted(tab->path);
                       tab->persistenceFailed = !failure.empty() || tab->conflicted;
                       if (tab->persistenceFailed) {
                           error = "Save failed: " + (failure.empty() ? displayPath(tab->path) + ": file changed on disk" : failure);
                           return;
                       }
                       tab->savedText = *snapshot;
                       tab->savedFormat = format;
                       tab->checkedRevision = uint64_t(-1);
                       tab->uncertain = tab->conflicted = tab->removed = false;
                       message = "Saved " + tab->title;
                       if (fileAccessed) fileAccessed(key(tab->path), true);
                   };
                   if (persist) persist(std::move(complete));
                   else complete({});
               });
}

bool Workspace::save(uint64_t id)
{
    auto tab = find(id);
    if (!tab || tab->busy() || tab->path.empty()) return false;
    if (tab->uncertain) {
        error = "Reopen the file or save to another path after the uncertain write.";
        return false;
    }
    if (tab->removed) {
        tab->conflicted = true;
        return false;
    }
    error.clear();
    tab->saving = true;
    write(id, tab->path, tab->stamp, tab->document.text(), tab->format);
    return true;
}

bool Workspace::saveAs(uint64_t id, const storage::Path& path)
{
    auto tab = find(id);
    if (!tab || tab->busy() || path.empty()) return false;
    auto destination = key(path);
    if (!tab->path.empty() && key(tab->path) == destination && !tab->removed) return save(id);
    for (const auto& other : tabs) {
        if (other->id != id && !other->path.empty() && key(other->path) == destination) {
            error = "The destination is already open in another tab.";
            return false;
        }
    }
    // The native Save dialog confirms replacement; the writer still checks a disk baseline.
    replace(id, path);
    return true;
}

void Workspace::replace(uint64_t id, const storage::Path& path)
{
    auto tab = find(id);
    auto snapshot = tab->document.text();
    auto format = tab->format;
    error.clear();
    tab->saving = true;
    files.open(path, {true, fileLimit}, [this, id, path = path, snapshot = std::move(snapshot), format](storage::Result<storage::LoadedFile> result) mutable {
        auto tab = find(id);
        if (!tab) return;
        if (!result) {
            tab->saving = false;
            error = "Save failed: " + result.error.message;
            return;
        }
        write(id, path, std::move(result.value.stamp), std::move(snapshot), format);
    });
}

bool Workspace::overwrite(uint64_t id)
{
    auto tab = find(id);
    if (!tab || tab->busy() || tab->path.empty()) return false;
    tab->conflicted = false;
    if (!resolve) {
        if (tab->removed) {
            error.clear();
            tab->saving = true;
            write(id, tab->path, {}, tab->document.text(), tab->format);
        } else replace(id, tab->path);
        return true;
    }
    error.clear();
    tab->saving = true;
    resolve(tab->path, true, [this, id](const std::string& failure) {
        auto tab = find(id);
        if (!tab) return;
        tab->saving = false;
        if (!failure.empty()) error = "Save failed: " + failure;
        else replace(id, tab->path);
    });
    return true;
}

bool Workspace::reload(uint64_t id)
{
    auto tab = find(id);
    if (!tab || tab->busy() || tab->path.empty()) return false;
    error.clear();
    tab->conflicted = false;
    tab->loading = true;
    if (!resolve) {
        load(id);
        return true;
    }
    resolve(tab->path, false, [this, id](const std::string& failure) {
        auto tab = find(id);
        if (!tab) return;
        if (failure.empty()) return load(id);
        tab->loading = false;
        error = "Reload failed: " + failure;
    });
    return true;
}

void Workspace::refresh()
{
    for (const auto& tab : tabs) {
        if (tab->busy() || tab->path.empty() || !tab->stamp.exists() || tab->conflicted || tab->dirty()) continue;
        files.open(tab->path, {false, fileLimit}, [this, id = tab->id, revision = tab->document.revision()](storage::Result<storage::LoadedFile> result) {
            auto tab = find(id);
            if (!result || !tab || tab->busy() || tab->document.revision() != revision || result.value.stamp.digest() == tab->stamp.digest()) return;
            if (!tab->document.text(result.value.text)) return;
            tab->format = tab->savedFormat = result.value.format;
            tab->stamp = std::move(result.value.stamp);
            tab->savedText = tab->document.text();
            tab->checkedRevision = uint64_t(-1);
        });
    }
}

void Workspace::load(uint64_t id)
{
    files.open(find(id)->path, {false, fileLimit}, [this, id](storage::Result<storage::LoadedFile> result) {
        auto tab = find(id);
        if (!tab) return;
        tab->loading = false;
        if (!result || !tab->document.text(result.value.text)) {
            error = "Reload failed: " + displayPath(tab->path) + (result ? "" : ": " + result.error.message);
            return;
        }
        tab->format = tab->savedFormat = result.value.format;
        tab->stamp = std::move(result.value.stamp);
        tab->savedText = tab->document.text();
        tab->checkedRevision = uint64_t(-1);
        tab->persistenceFailed = tab->uncertain = tab->removed = false;
        message = "Reloaded " + tab->title;
    });
}

bool Workspace::saveCopy(uint64_t id, const storage::Path& path)
{
    auto tab = find(id);
    if (!tab || tab->loading || path.empty()) return false;
    auto destination = key(path);
    for (const auto& other : tabs) {
        if (!other->path.empty() && key(other->path) == destination) {
            error = "The destination is already open in a tab.";
            return false;
        }
    }
    error.clear();
    files.open(path, {true, fileLimit}, [this, path, text = tab->document.text(), format = tab->format](storage::Result<storage::LoadedFile> result) mutable {
        if (!result) {
            error = "Export failed: " + result.error.message;
            return;
        }
        files.save(path, std::move(text), {format, std::move(result.value.stamp), fileLimit}, [this, path](const storage::SaveResult& saved) {
            if (saved) message = "Exported to " + displayName(path);
            else error = "Export failed: " + displayPath(path) + ": " + saved.error.message;
        });
    });
    return true;
}

bool Workspace::rename(uint64_t id, const storage::Path& filename)
{
    return relocate(id, filename, true);
}

bool Workspace::move(uint64_t id, const storage::Path& directory)
{
    return relocate(id, directory, false);
}

bool Workspace::relocate(uint64_t id, const storage::Path& target, bool rename)
{
    auto tab = find(id);
    if (!tab || busy() || !tab->stamp.exists() || tab->uncertain || tab->persistenceFailed) return false;
    // Opened files keep this form, so the moved file still matches its listing.
    auto destination = key(rename ? tab->path.parent_path() / target : target / tab->path.filename());
    for (const auto& other : tabs) {
        if (other->id != id && !other->path.empty() && key(other->path) == destination) {
            error = "The destination is already open in another tab.";
            return false;
        }
    }
    auto result = rename ? storage::rename(tab->path, target, tab->stamp) : storage::move(tab->path, target, tab->stamp);
    if (!result) {
        error = (rename ? "Rename failed: " : "Move failed: ") + result.error.message;
        return false;
    }
    error.clear();
    auto done = rename ? "Renamed to " + displayName(destination) : "Moved to " + displayName(destination.parent_path());
    if (fileRemoved) fileRemoved(tab->path);
    tab->path = std::move(destination);
    tab->title = displayName(tab->path);
    tab->stamp = std::move(result.value);
    if (fileWritten) fileWritten(tab->path);
    if (persist) {
        tab->saving = true;
        persist([this, id, rename, done = std::move(done)](const std::string& failure) {
            auto tab = find(id);
            tab->saving = false;
            tab->persistenceFailed = !failure.empty();
            if (failure.empty()) message = done;
            else error = std::string(rename ? "File renamed" : "File moved") + ", but storage could not be synchronized: " + failure;
        });
    } else message = std::move(done);
    return true;
}

bool Workspace::remove(uint64_t id)
{
    auto tab = find(id);
    if (!tab || busy() || !tab->stamp.exists() || tab->uncertain || tab->persistenceFailed) return false;
    storage::Result<storage::Path> removed;
    if (useTrash) removed = storage::trash(tab->path, tab->stamp);
    else removed.error = storage::remove(tab->path, tab->stamp);
    if (removed.error) {
        error = "Delete failed: " + removed.error.message;
        return false;
    }
    error.clear();
    trashed = std::move(removed.value);
    if (fileRemoved) fileRemoved(tab->path);
    if (fileWritten && !trashed.empty()) fileWritten(trashed);
    auto complete = [this, id, trash = useTrash](const std::string& failure) {
        auto tab = find(id);
        tab->saving = false;
        if (!failure.empty()) {
            tab->uncertain = true;
            error = "File removed, but storage could not be synchronized: " + failure;
            return;
        }
        message = trash ? "Moved " + tab->title + " to Trash" : "Deleted " + tab->title;
        erase(id);
    };
    if (persist) {
        tab->saving = true;
        persist(std::move(complete));
    } else complete({});
    return true;
}

void Workspace::deselect(uint64_t id)
{
    if (selected != id) return;
    auto index = size_t(std::find_if(tabs.begin(), tabs.end(), [=](const auto& tab) { return tab->id == id; }) - tabs.begin());
    selected = 0;
    // The next document follows, or the previous one at the end.
    for (auto i = index + 1; !selected && i < tabs.size(); ++i)
        if (tabs[i]->in(layout)) selected = tabs[i]->id;
    for (auto i = index; !selected && i-- > 0;)
        if (tabs[i]->in(layout)) selected = tabs[i]->id;
}

void Workspace::erase(uint64_t id)
{
    auto found = std::find_if(tabs.begin(), tabs.end(), [=](const auto& tab) { return tab->id == id; });
    if (found == tabs.end()) return;
    deselect(id);
    tabs.erase(found);
    if (pendingSelection == id) pendingSelection = 0;
}

bool Workspace::close(uint64_t id, bool discard)
{
    auto tab = find(id);
    if (!tab || tab->busy()) return false;
    // Another layout keeps the document with its changes.
    if (tab->layouts & ~(1 << size_t(layout))) {
        deselect(id);
        tab->layouts &= ~(1 << size_t(layout));
        return true;
    }
    if (tab->dirty() && !discard) return false;
    erase(id);
    return true;
}

}  // namespace tn
