#include "editor_app.h"
#include "app_identity.h"
#include <thornote/platform/clipboard.h>
#include <thornote/platform/display_text.h>
#include <ui/ui.h>
#include <ui/core/text/internal.h>
#include <algorithm>
#include <exception>
#include <cmath>
#include <limits>
#ifdef __EMSCRIPTEN__
#include <thornote/platform/emscripten/browser_files.h>
#endif

namespace tn
{

namespace
{
enum class MarkdownModifier
{
    Primary,
    Shift,
    Alt
};
struct MarkdownCommand
{
    const char* id;
    const char* title;
    char key;
    MarkdownModifier modifier;
    ui::MarkdownFormat format;
    unsigned level = 1;
};

using Format = ui::MarkdownFormat;
using Modifier = MarkdownModifier;
constexpr MarkdownCommand markdownCommands[] = {
    {"markdown.bold", "Toggle bold", 'B', Modifier::Primary, Format::Bold},
    {"markdown.italic", "Toggle italic", 'I', Modifier::Primary, Format::Italic},
    {"markdown.code", "Toggle inline code", 'E', Modifier::Primary, Format::Code},
    {"markdown.strike", "Toggle strikethrough", 'X', Modifier::Shift, Format::Strike},
    {"markdown.link", "Insert or edit link", 'K', Modifier::Primary, Format::Link},
    {"markdown.quote", "Toggle block quote", '.', Modifier::Shift, Format::Quote},
    {"markdown.orderedList", "Toggle numbered list", '7', Modifier::Shift, Format::OrderedList},
    {"markdown.bulletList", "Toggle bullet list", '8', Modifier::Shift, Format::BulletList},
    {"markdown.taskList", "Toggle task list", '9', Modifier::Shift, Format::TaskList},
    {"markdown.heading1", "Toggle heading 1", '1', Modifier::Alt, Format::Heading, 1},
    {"markdown.heading2", "Toggle heading 2", '2', Modifier::Alt, Format::Heading, 2},
    {"markdown.heading3", "Toggle heading 3", '3', Modifier::Alt, Format::Heading, 3},
    {"markdown.heading4", "Toggle heading 4", '4', Modifier::Alt, Format::Heading, 4},
    {"markdown.heading5", "Toggle heading 5", '5', Modifier::Alt, Format::Heading, 5},
    {"markdown.heading6", "Toggle heading 6", '6', Modifier::Alt, Format::Heading, 6},
};

bool inside(const storage::Path& folder, const storage::Path& path)
{
    return std::mismatch(folder.begin(), folder.end(), path.begin(), path.end()).first == folder.end();
}
}  // namespace

bool EditorApp::markdownShortcut(const KeyEvent& event)
{
    const auto& keys = event.modifiers;
    if (!editorFocus || settings.active || keys.control == keys.meta || (keys.shift && keys.alt) || event.altGr) return false;
    auto modifier = keys.shift ? Modifier::Shift : keys.alt ? Modifier::Alt
                                                            : Modifier::Primary;
    auto key = uint32_t(event.key);
    // Digits and the period follow their key position, USB HID usages 30-38 and 55.
    if (key >= 'a' && key <= 'z') key = 'A' + key - 'a';
    else if (event.scancode >= 30 && event.scancode <= 38) key = '1' + event.scancode - 30;
    else if (event.scancode == 55) key = '.';
    for (const auto& command : markdownCommands) {
        if (key != uint32_t(command.key) || modifier != command.modifier) continue;
        if (!event.repeat) commands.execute(command.id);
        return true;
    }
    return false;
}

EditorApp::EditorApp(const std::function<void()>& wake, const storage::Path& settingsDirectory) :
    workspace(wake), settingsDirectory(settingsDirectory), noteBrowser(wake), session(wake)
{
    chrome.window.customTitleBar = nativeWindowChromeAvailable();
    bundledFonts = {ui::loadFont(utf8(appData("assets/Pretendard-Regular.ttf")).c_str()), ui::loadFont(utf8(appData("assets/Pretendard-Bold.ttf")).c_str())};
    lineNumberFont = ui::loadFont(utf8(appData("assets/DejaVuSansMono.ttf")).c_str());
    editorFont = bundledFonts[0];
    context.iconLoader([this](std::string_view name) {
        auto asset = emojiAssets.load(name, context.time());
        if (name.starts_with("emoji/") && emojiAssets.pending()) context.requestFrameAt(context.time() + .05);
        if (!asset && name.starts_with("emoji/")) {
            static auto pending = [] {
                auto asset = std::make_shared<ui::IconAsset>();
                asset->name = "emoji/pending";
                asset->mime = "svg";
                asset->tint = false;
                asset->data = R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24"><g fill="#929292"><circle cx="6" cy="12" r="1.5"/><circle cx="12" cy="12" r="1.5"/><circle cx="18" cy="12" r="1.5"/></g></svg>)";
                return asset;
            }();
            return std::shared_ptr<const ui::IconAsset>(pending);
        }
        return asset;
    });
    layoutScript.iconAssets(settingsDirectory.empty() ? storage::Path{} : settingsDirectory / "icons",
                            [this](std::vector<ui::IconAsset> assets, std::string& error) { return context.icons(std::move(assets), error); });
    settings.sample.text("The quick brown fox jumps over the lazy dog.\n한글 가나다 · 中文 · 日本語 · 0123456789  () {} []");
    selectFont(fontChoice);
    context.fontFor = [this](std::string_view text, bool bold) {
        auto id = systemFonts.defaultFont(bold);
        // Labels are mostly ASCII, which every UI face draws.
        if (id && std::any_of(text.begin(), text.end(), [](unsigned char ch) { return ch >= 0x80; })) {
            labelCodepoints.clear();
            collectCodepoints(text, labelCodepoints);
            id = systemFonts.fontFor(id, labelCodepoints);
        }
        return id ? id : bundledFonts[bold];
    };
    workbench.resized = [this](std::string_view id, float value) {
        if (id == "collections") layout().sidebarWidth = value;
        else if (id == "documents") (composition == Layout::Note && !commandList ? layout().notesWidth : layout().sidebarWidth) = value;
    };
    Preferences saved;
    if (preferenceFile.load(settingsDirectory.empty() ? storage::Path{} : settingsDirectory / "settings.conf", saved)) {
        selectFont(saved.font);
        options.fontSize = saved.fontSize;
        uiZoom = saved.zoom;
        dark = saved.dark;
        tabs.options.style = ui::TabStyle(saved.tabStyle);
        noteBrowser.showHidden = saved.showHidden;
        layouts = saved.layouts;
        composition = saved.composition;
        workspace.show(composition);
        recent = std::move(saved.recent);
    }
    preferenceFile.track(preferences());
    themeProfiles.setDirectory(settingsDirectory.empty() ? storage::Path{} : settingsDirectory / "themes");
    applyAppearance();
    registerCommands();
    inputExtensions.setDirectory(settingsDirectory.empty() ? storage::Path{} : settingsDirectory / "extensions");
    auto& bar = layoutScript.titlebar();
    bar.tooltip = [this](std::string_view text, ui::Rect anchor) {
        hint = {std::string(text), anchor};
    };
    bar.menuAnchor = [this](std::string_view id, ui::Rect anchor) {
        if (menuRoot.empty() || menuRoot == id) menuButton = anchor;
    };
    bar.openMenu = [this](std::string_view id, ui::Rect anchor) {
        menuRoot = id;
        menuButton = anchor;
        openMenu(id);
    };
    tabs.activate = [this](uint64_t id) {
        if (id) activateDocument(id);
        else openSettings();
    };
    tabs.close = [this](uint64_t id) {
        if (id) requestClose(id);
        else closeSettings();
    };
    tabs.dragged = [this] {
        focusEditor(true);
    };
    welcome.open = [this](const storage::Path& path) {
        activateDocument(workspace.open(path, false));
    };
    workspace.fileAccessed = [this](const storage::Path& path, bool saved) {
        auto root = composition == Layout::Note ? recent.rootDirectory(path.parent_path()) : storage::Path{};
        recent.rememberFile(path, root.empty());
        if (!root.empty()) recent.rememberDirectory(root);
        noteBrowser.fileAccessed(path, saved);
        refreshNoteFiles();
    };
#ifdef __EMSCRIPTEN__
    workspace.persist = [wake](auto complete) {
        browserSync([complete = std::move(complete), wake](std::string error) {
            complete(std::move(error));
            if (wake) wake();
        });
    };
    workspace.fileWritten = browserWrite;
    workspace.fileRemoved = browserRemove;
    linkedFolder = browserLinkedFolder;
    unsyncedFolder = browserUnsynced;
    unlinkFolder = [wake](const storage::Path& path, bool save, auto complete) {
        browserUnlinkFolder(path, save, [complete = std::move(complete), wake](std::string error) {
            complete(std::move(error));
            if (wake) wake();
        });
    };
    workspace.conflicted = browserConflicted;
    workspace.resolve = [wake](const storage::Path& path, bool overwrite, auto complete) {
        browserResolveConflict(path, overwrite, [complete = std::move(complete), wake](std::string error) {
            complete(std::move(error));
            if (wake) wake();
        });
    };
    auto writing = [this](const storage::Path& path) {
        return workspace.writing(path);
    };
    browserFilesChanged(writing, [this, wake] {
        workspace.refresh();
        refreshNoteFiles(true);
        if (wake) wake();
    });
    exportFile = [this](uint64_t id) {
        if (auto tab = workspace.find(id)) browserExport(utf8(suggestedSavePath(id).filename()), tab->document.text(), tab->format);
    };
#else
    exportFile = [this](uint64_t id) {
        if (dialog || !chooseFile) return;
        dialog = true;
        focusEditor(false);
        chooseFile(true, suggestedSavePath(id), [this, id](const std::vector<std::string>& paths, const std::string& error) {
            dialog = false;
            if (!error.empty()) workspace.error = error;
            else if (!paths.empty()) workspace.saveCopy(id, utf8Path(paths.front()));
            focusEditor(prompt == Prompt::None && !palette);
        });
    };
#endif
}

EditorApp::~EditorApp()
{
    if (session.enabled() && !workspace.busy()) checkpointSession(true);
    flushPreferences(true);
}

void EditorApp::openPath(const storage::Path& path)
{
    std::error_code error;
    if (!std::filesystem::is_directory(path, error)) {
        activateDocument(workspace.open(path));
        return;
    }
    auto directory = std::filesystem::absolute(path, error);
    if (error) {
        workspace.error = "Cannot resolve directory: " + error.message();
        return;
    }
    recent.importDirectory(directory);
    folderWorkspace = true;
    layouts[size_t(Layout::Note)].sidebar = true;
    setLayout(Layout::Note);
    selectNoteFolder(recent.directories.front());
}

void EditorApp::setLayoutDirectory(storage::Path path)
{
    layoutScript.iconAssets(path / "icons",
                            [this](std::vector<ui::IconAsset> assets, std::string& error) { return context.icons(std::move(assets), error); });
    layoutScript.setDirectory(std::move(path));
}

DocumentTab* EditorApp::target() const
{
    return palette ? workspace.find(paletteTarget) : visibleDocument();
}

bool EditorApp::fileOnDisk() const
{
    auto tab = target();
    return tab && tab->stamp.exists() && !tab->uncertain && !tab->persistenceFailed && !workspace.busy() && !dialog && prompt == Prompt::None;
}

void EditorApp::configure(DocumentTab& tab)
{
    prepareFont(tab);
    if (tab.configured) return;
    tab.editor.theme(theme);
    tab.editor.options(options);
    tab.widgets.attach(tab.editor);
    tab.editor.readClipboard = readClipboardText;
    tab.editor.writeClipboard = writeClipboardText;
    tab.configured = true;
}

void EditorApp::prepareFont(DocumentTab& tab, std::string_view added)
{
    bool changed = false;
    if (tab.preparedFont != editorFont) {
        tab.codepoints.clear();
        collectCodepoints(tab.document.text(), tab.codepoints);
        changed = true;
    } else if (tab.fontRevision != tab.document.revision()) {
        // Only changed text can add codepoints.
        std::string_view text = tab.document.text();
        size_t start = 0, end = 0;
        auto status = tab.document.changedSince(tab.fontRevision, start, end);
        if (status == tn::ChangeStatus::Untracked) start = 0, end = text.size();
        if (status != tn::ChangeStatus::Unchanged) changed |= collectCodepoints(text.substr(start, end - start), tab.codepoints);
    }
    if (!added.empty()) changed |= collectCodepoints(added, tab.codepoints);
    tab.fontRevision = tab.document.revision();
    tab.preparedFont = editorFont;
    if (changed) {
        auto& fonts = ui::detail::fontManager();
        auto bold = editorFont && editorFont <= fonts.fonts().size() ? fonts.find(fonts.fonts()[editorFont - 1].family, 700) : 0;
        std::vector<uint32_t> point;
        for (auto preferred : {editorFont, bold == editorFont ? ui::FontId(0) : bold}) {
            if (!preferred) continue;
            for (auto cp : tab.codepoints) {
                if (fonts.glyph(preferred, cp) || fonts.cachedFallback(preferred, cp)) continue;
                point.assign(1, cp);
                auto substitute = systemFonts.fontFor(preferred, point);
                fonts.preferFallback(preferred, cp, substitute);
            }
        }
        // Keep the document face stable; the editor resolves missing glyphs per run.
        tab.editor.font(editorFont, lineNumberFont);
    }
}

void EditorApp::focusEditor(bool focus)
{
    auto active = visibleDocument();
    bool selected = focus && chrome.focused && active && !active->loading;
    if (!selected || !editorFocus) composing = false;
    editorFocus = selected;
    if (selected) context.focus("editor");
    else if (context.focused() == "editor") context.focus("");
}

void EditorApp::setLayout(Layout value)
{
    auto previous = composition;
    composition = value;
    workspace.show(value);
    // The focused document follows the switch, while each layout keeps its own documents.
    if (value != previous) workspace.select(workspace.selection(previous));
    commandList = false;
    documentScroll = 0;
    collectionOffset = 0;
    revealDocument = true;
    applyAppearance();
    focusEditor(!palette && prompt == Prompt::None && !dialog && menu.empty());
}

void EditorApp::applyAppearance()
{
    previews.clear();
    nextPreview = 0;
    themeProfiles.refresh(dark);
    auto target = themeProfiles.profile(dark).colors;
    if (width <= 0 || height <= 0 || sameThemeColors(theme, target)) {
        themeTransition.reset();
        theme = std::move(target);
    } else if (!themeTransition || !sameThemeColors(themeTransition->to, target)) {
        themeTransition = ThemeTransition{theme, std::move(target), {}};
    } else themeTransition->to = std::move(target);
    options.lineNumbers = layout().lineNumbers;
    options.padding = 16;
    settings.preview.theme(theme);
    for (const auto& tab : workspace.documents())
        tab->editor.theme(theme);
    applyEditorOptions();
}

void EditorApp::setFontSize(float size)
{
    size = std::min(size, ui::TextEditorOptions::maxFontSize);
    if (size <= 0 || size == options.fontSize) return;
    options.fontSize = size;
    applyEditorOptions();
}

void EditorApp::stepZoom(int direction)
{
    auto level = std::lower_bound(std::begin(zoomLevels), std::end(zoomLevels), uiZoom - 0.001f);
    if (direction > 0) level = std::upper_bound(level, std::end(zoomLevels), uiZoom + 0.001f);
    else if (level != std::begin(zoomLevels)) --level;
    if (level != std::end(zoomLevels)) uiZoom = *level;
}

void EditorApp::applyEditorOptions()
{
    auto preview = options;
    preview.padding = 8;
    preview.lineNumbers = preview.readOnly = true;
    preview.markdown = false;
    settings.preview.options(preview);
    // Publish the engine-accepted size to app controls and the document view.
    options.fontSize = settings.preview.options().fontSize;
    // A zoom lays out the whole document, so hidden ones wait until they are shown.
    if (auto tab = visibleDocument()) applyEditorOptions(*tab);
}

void EditorApp::applyEditorOptions(DocumentTab& tab)
{
    auto& editor = tab.editor;
    // A pending saved view replaces the anchored scroll, so anchoring would only cost layouts.
    bool zoom = !tab.restoreView && editor.options().fontSize != options.fontSize;
    auto anchor = zoom ? editor.caretRect() : ui::Rect{};
    editor.options(options);
    if (zoom) {
        auto caret = editor.caretRect();
        auto area = editor.textViewport();
        float horizontal = caret.x + editor.scrollX() + 3 <= area.x + area.w ? 0 : editor.scrollX() + caret.x - anchor.x;
        editor.scroll(horizontal, editor.scrollY() + (caret.y + caret.h / 2) - (anchor.y + anchor.h / 2));
    }
}

void EditorApp::editorCommand(ui::Key key)
{
    auto tab = target();
    if (!tab || tab->loading) return;
    configure(*tab);
    auto& editor = tab->editor;
    std::string error;
    try {
        if (key == ui::Key::Z) editor.undo();
        else if (key == ui::Key::Y) editor.redo();
        else if (key == ui::Key::A) editor.selectAll();
        else if (key == ui::Key::V && editor.readClipboard) editor.insert(editor.readClipboard(), error);
        else if (editor.copy()) {
            if (key == ui::Key::X) editor.insert("", error);
        }
    } catch (const std::exception& failure) {
        error = failure.what();
    }
    if (!error.empty()) workspace.error = std::move(error);
}

void EditorApp::registerCommands()
{
    // The layout script may turn any of these commands off.
    auto add = [this](std::string id, std::string title, std::string category, std::string shortcut, std::function<void()> run,
                      std::function<bool()> available = {}, std::string reason = {}) {
        if (!available && reason.empty()) reason = "Turned off in this layout";
        auto allowed = [this, id, available = std::move(available)] {
            return !layoutScript.disables(id) && (!available || available());
        };
        commands.add({std::move(id), std::move(title), std::move(category), std::move(shortcut), std::move(run), std::move(allowed), std::move(reason)});
    };
    auto ready = [this] {
        return target() && !target()->loading;
    };
    auto editable = [this, ready] {
        return ready() && !target()->editor.options().readOnly;
    };
    auto writable = [this] {
        return target() && !target()->busy() && !dialog;
    };
    auto onDisk = [this] {
        return fileOnDisk();
    };
    auto pickFolder = [this](const storage::Path& initial, std::function<void(const storage::Path&)> chosen) {
        dialog = true;
        focusEditor(false);
        chooseFolder(initial, [this, chosen = std::move(chosen)](const std::vector<std::string>& paths, const std::string& error) {
            dialog = false;
            focusEditor(prompt == Prompt::None && !palette);
            if (!error.empty()) workspace.error = error;
            else if (!paths.empty()) chosen(utf8Path(paths.front()));
        });
    };
    add("file.new", "New document", "File", "Mod+N", [this] {
        auto& tab = workspace.create();
        settings.active = false;
        if (composition == Layout::Note) {
            noteSearch = {};
            if (collection == "favorites") favorites.insert(tab.id);
            else if (collection.compare(0, 7, "folder:") == 0) {
                auto untitled = [this](const storage::Path& folder) {
                    for (unsigned number = 1;; ++number) {
                        auto path = folder / utf8Path("Untitled " + std::to_string(number) + ".md");
                        std::error_code error;
                        auto open = std::any_of(workspace.documents().begin(), workspace.documents().end(), [&](const auto& document) { return document->path == path; });
                        if (!open && !std::filesystem::exists(std::filesystem::symlink_status(path, error))) return path;
                    }
                };
                workspace.saveAs(tab.id, untitled(utf8Path(collection.substr(7))));
            } else if (collection != "all") collection = "unsaved";
            if (collection == "all") noteFileScroll = 0;
        }
        focusEditor(true);
    });
    add("file.open", "Open files...", "File", "Mod+O", [this] {
        if (dialog || !chooseFile) return;
        findDirectory = recent.directories.empty() ? storage::Path{} : recent.directories.front();
        dialog = true;
        focusEditor(false);
        chooseFile(false, findDirectory, [this](const std::vector<std::string>& paths, const std::string& error) { dialogResult(false, 0, paths, error); }); }, [this] { return !dialog; });
    add("file.recent", "Open recent file", "File", "Mod+P", [this] {
        if (prompt != Prompt::None || dialog) return;
        if (!menu.empty()) closeMenu();
        paletteTarget = visibleDocument() ? visibleDocument()->id : 0;
        paletteState = {};
        recentCommands.release("recent");
        for (size_t i = 0; i < recent.files.size(); ++i) {
            auto path = recent.files[i];
            recentCommands.add({.id = "recent/" + std::to_string(i), .title = displayName(path), .category = displayPath(path.parent_path()), .run = [this, path] { activateDocument(workspace.open(path, false)); }, .owner = "recent"});
        }
        palette = recentPalette = true;
        focusEditor(false);
        context.focus("palette/search"); }, [this] { return !dialog; });
    add("file.export", "Export document...", "File", "", [this] { exportFile(target()->id); }, [this, ready] { return ready() && bool(exportFile); }, "No document is ready");
    add("file.save", "Save document", "File", "Mod+S", [this] { if (auto tab = target()) save(tab->id); }, writable, "No document is ready, or a file operation is pending");
    add("file.saveAs", "Save document as...", "File", "Mod+Shift+S", [this] { if (auto tab = target()) save(tab->id, true); }, writable, "No document is ready, or a file operation is pending");
    add("file.rename", "Rename file...", "File", "", [this] { requestFilePrompt(Prompt::Rename); }, onDisk, "A saved file must be open and ready");
    add("file.delete", "Delete file...", "File", "", [this] { requestFilePrompt(Prompt::Delete); }, onDisk, "A saved file must be open and ready");
    add("file.close", "Close tab", "File", "Mod+W", [this] { if (settings.active) closeSettings(); else if (auto tab = target()) requestClose(tab->id); }, [this, writable] { return settings.active || writable(); }, "No tab is ready to close");
    add("file.quit", "Quit editor", "File", "Mod+Q", [this] { requestQuit(); });
    add("edit.undo", "Undo", "Edit", "Mod+Z", [this] { editorCommand(ui::Key::Z); }, [this, editable] { return editable() && target()->document.canUndo(); }, "Nothing to undo");
    add("edit.redo", "Redo", "Edit", "Mod+Shift+Z", [this] { editorCommand(ui::Key::Y); }, [this, editable] { return editable() && target()->document.canRedo(); }, "Nothing to redo");
    auto markdown = [this, editable] {
        return editable() && !composing && !target()->editor.composing() && (target()->configured ? target()->editor.options().markdown : options.markdown);
    };
    for (const auto& command : markdownCommands) {
        std::string shortcut = "Mod+";
        if (command.modifier == Modifier::Alt) shortcut += "Alt+";
        if (command.modifier == Modifier::Shift) shortcut += "Shift+";
        shortcut += command.key;
        add(command.id, command.title, "Markdown", std::move(shortcut), [this, command] {
                auto& tab = *target();
                configure(tab);
                tab.editor.formatMarkdown(command.format, command.level); }, markdown);
    }
    for (const auto& entry : std::vector<std::pair<const char*, ui::Key>>{{"copy", ui::Key::C}, {"cut", ui::Key::X}, {"paste", ui::Key::V}, {"selectAll", ui::Key::A}}) {
        auto key = entry.second;
        const char* title = key == ui::Key::C ? "Copy selection" : key == ui::Key::X ? "Cut selection"
            : key == ui::Key::V                                                      ? "Paste"
                                                                                     : "Select all";
        const char* shortcut = key == ui::Key::C ? "Mod+C" : key == ui::Key::X ? "Mod+X"
            : key == ui::Key::V                                                ? "Mod+V"
                                                                               : "Mod+A";
        auto available = [this, key, ready] {
            if (!ready()) return false;
            if ((key == ui::Key::X || key == ui::Key::V) && target()->editor.options().readOnly) return false;
            return (key != ui::Key::C && key != ui::Key::X) || !target()->editor.session().selection().empty();
        };
        add(std::string("edit.") + entry.first, title, "Edit", shortcut, [this, key] { editorCommand(key); }, available, "No document or text selection is available");
    }
    auto searchable = [this, ready] {
        return ready() && !target()->editor.composing();
    };
    auto matches = [this, searchable] {
        return find.open && searchable() && find.found(*target());
    };
    auto replaceable = [matches, editable] {
        return matches() && editable();
    };
    add("edit.find", "Find", "Edit", "Mod+F", [this] { openFind(); }, searchable);
#ifdef __APPLE__
    const char* replaceShortcut = "Mod+Alt+F";
#else
    const char* replaceShortcut = "Mod+H";
#endif
    add("edit.replace", "Find and replace", "Edit", replaceShortcut, [this] { openFind(true); }, searchable);
    add("edit.find.next", "Find next", "Edit", "Mod+G", [this] { find.step(visibleDocument(), 1); }, matches);
    add("edit.find.previous", "Find previous", "Edit", "Mod+Shift+G", [this] { find.step(visibleDocument(), -1); }, matches);
    add("edit.find.close", "Close find", "Edit", "Escape", [this] {
        find.open = false;
        updateFind();
        focusEditor(true); }, [this] { return find.open; });
    add("edit.replace.toggle", "Toggle replacement field", "Edit", "", [this] {
        if (!find.open) openFind(true);
        else find.toggleReplace(); }, searchable);
    add("edit.replace.current", "Replace current match", "Edit", "", [this] { find.substitute(visibleDocument(), false); }, replaceable);
    add("edit.replace.all", "Replace all matches", "Edit", "", [this] { find.substitute(visibleDocument(), true); }, replaceable);
    add("ui.commands.open", "Open Command Palette", "Commands", "Mod+Shift+P", [this] { openPalette(); });
    add("settings.open", "Open Settings", "Settings", "Mod+,", [this] { openSettings(); });
    add("settings.editor.open", "Open editor settings", "Settings", "", [this] {
        settings.category = 0;
        settings.search = {};
        settings.scroll = 0;
        openSettings();
    });
    add("settings.font.open", "Choose editor font", "Settings", "", [this] {
        commands.execute("settings.editor.open");
        context.focus("settings/fonts/search");
    });
    add("view.commands.toggle", "Toggle Command List", "Commands", "", [this] {
        layout().sidebar = true; commandList = !commandList;
        if (commandList) { focusEditor(false); context.focus("sidebar/commands/search"); }
        else focusEditor(true); }, [this] { return !layoutScript.enabled() || layoutScript.hasView(composition, "documents"); }, "This layout has no navigation view; use the Command Palette or edit the layout script");
    add("folder.remove", "Close folder", "Folders", "", [this] { requestCloseFolder(); }, [this] { return !menuFolder.empty() && !unlinking; }, "Right-click a folder in Note to choose an item");
    add("folder.open", "Open folder...", "Folders", "", [this, pickFolder] { pickFolder(recent.directories.empty() ? storage::Path{} : recent.directories.front(), [this](const storage::Path& path) { openPath(path); }); }, [this] { return chooseFolder && !dialog; }, "Turned off in this layout, or no folder dialog is available");
    add("view.lineNumbers.toggle", "Toggle line numbers", "View", "", [this] { layout().lineNumbers = !layout().lineNumbers; applyAppearance(); });
    add("layout.memo", "Use Memo layout", "Layout", "", [this] { setLayout(Layout::Memo); });
    add("layout.note", "Use Note layout", "Layout", "", [this] { setLayout(Layout::Note); });
    add("layout.script.edit", "Edit current layout script", "Layout", "", [this] { editLayoutScript(); });
    add("layout.titlebar.edit", "Edit title bar script", "Layout", "", [this] { editLayoutScript(true); });
    add("layout.script.reload", "Reload current layout script", "Layout", "", [this] { layoutScript.refresh(composition, layoutScriptState(), true, true); });
    add("extensions.edit", "Edit input extensions", "Input extensions", "", [this] {
        std::string error;
        auto path = inputExtensions.edit(error);
        if (!error.empty()) workspace.error = std::move(error);
        else openPath(path); });
    add("extensions.reload", "Reload input extensions", "Input extensions", "", [this] { inputExtensions.reload(); });
    add("extensions.disable", "Disable input extensions", "Input extensions", "", [this] { inputExtensions.setEnabled(false); });
    add("extensions.enable", "Enable input extensions", "Input extensions", "", [this] { inputExtensions.setEnabled(true); });
    add("note.favorite.toggle", "Add / remove favorite", "Notes", "", [this] {
        // Note lists the favorites, so it holds them.
        if (auto tab = target(); tab && !favorites.erase(tab->id)) {
            favorites.insert(tab->id);
            tab->layouts |= 1 << size_t(Layout::Note);
        }
        focusEditor(true); }, ready, "No document is ready");
    add("note.duplicate", "Duplicate note", "Notes", "", [this] {
        auto source = target();
        // A saved note gets a copy beside it, numbered when the name is taken.
        storage::Path destination;
        if (!source->path.empty()) {
            auto stem = utf8(source->path.stem()) + " copy";
            auto extension = utf8(source->path.extension());
            std::error_code error;
            destination = source->path.parent_path() / utf8Path(stem + extension);
            for (int number = 2; std::filesystem::exists(destination, error); ++number) {
                auto name = stem + " " + std::to_string(number);
                name += extension;
                destination.replace_filename(utf8Path(name));
            }
        }
        auto& copy = workspace.create();
        copy.document.text(source->document.text());
        copy.format = source->format;
        if (composition == Layout::Note && collection == "favorites") favorites.insert(copy.id);
        if (!destination.empty()) workspace.saveAs(copy.id, destination);
        focusEditor(true); }, ready, "No document is ready");
    add("note.move.choose", "Move note to folder...", "Notes", "", [this, pickFolder] {
        auto tab = target();
        pickFolder(tab->path.parent_path(), [this, id = tab->id](const storage::Path& path) { moveNote(id, path); }); }, [this, onDisk] { return onDisk() && chooseFolder; }, "A saved note must be open, and a folder dialog available");
    add("theme.light", "Use light appearance", "Appearance", "", [this] { dark = false; applyAppearance(); });
    add("theme.dark", "Use dark appearance", "Appearance", "", [this] { dark = true; applyAppearance(); });
    add("theme.toggle", "Switch light / dark theme", "Appearance", "", [this] { dark = !dark; applyAppearance(); });
    add("theme.edit", "Edit current theme", "Appearance", "", [this] { editTheme(); });
    add("theme.reload", "Reload theme", "Appearance", "", [this] { themeProfiles.refresh(dark, true); applyAppearance(); });
    add("window.close", "Close window", "Window", "", [this] { requestQuit(); });
    add("window.minimize", "Minimize window", "Window", "", [this] { changeWindow(WindowAction::Minimize); }, [this] { return bool(changeWindow) && !chrome.window.fullscreen; });
    add("window.maximize", "Maximize / restore window", "Window", "", [this] { changeWindow(WindowAction::Maximize); }, [this] { return bool(changeWindow) && !chrome.window.fullscreen; });
    add("window.fullscreen", "Enter / leave full screen", "Window", "", [this] { changeWindow(WindowAction::Fullscreen); }, [this] { return bool(changeWindow); });
    add("tabs.connected", "Use connected tabs", "Appearance", "", [this] { tabs.options.style = ui::TabStyle::Connected; });
    add("tabs.segmented", "Use segmented tabs", "Appearance", "", [this] { tabs.options.style = ui::TabStyle::Segmented; });
    add("tabs.underline", "Use underlined tabs", "Appearance", "", [this] { tabs.options.style = ui::TabStyle::Underline; });
    add("editor.font.increase", "Increase editor font size", "Appearance", "Mod++", [this] { setFontSize(options.fontSize + 1); }, [this] { return options.fontSize < ui::TextEditorOptions::maxFontSize; });
    add("editor.font.decrease", "Decrease editor font size", "Appearance", "Mod+-", [this] { setFontSize(options.fontSize - std::min(1.0f, options.fontSize / 2)); });
    add("editor.font.reset", "Reset editor font size", "Appearance", "Mod+0", [this] { setFontSize(16); });
    add("view.zoom.in", "Zoom in", "Appearance", "Mod+Alt++", [this] { stepZoom(1); }, [this] { return uiZoom < maxZoom; });
    add("view.zoom.out", "Zoom out", "Appearance", "Mod+Alt+-", [this] { stepZoom(-1); }, [this] { return uiZoom > minZoom; });
    add("view.zoom.reset", "Reset zoom", "Appearance", "Mod+Alt+0", [this] { uiZoom = 1; });
    add("tab.next", "Next tab", "Tabs", "Mod+Tab", [this] { cycleTabs(1); }, [this] { return documentCount() + settings.open > 1; }, "Only one tab is open");
    add("tab.previous", "Previous tab", "Tabs", "Mod+Shift+Tab", [this] { cycleTabs(-1); }, [this] { return documentCount() + settings.open > 1; }, "Only one tab is open");
    add("file.lineEndings.lf", "Convert output line endings to LF", "File", "", [this] { if (auto tab = target()) tab->format.ending = storage::LineEnding::Lf; }, ready, "No document is ready");
}

void EditorApp::openFind(bool replace)
{
    auto tab = target();
    if (!tab || tab->loading || tab->editor.composing()) return;
    configure(*tab);
    focusEditor(false);
    find.show(*tab, replace);
    find.step(visibleDocument(), 0);
}

void EditorApp::openPalette()
{
    if ((palette && !recentPalette) || prompt != Prompt::None || dialog) return;
    if (!menu.empty()) closeMenu();
    syncMoveFolders();
    paletteTarget = visibleDocument() ? visibleDocument()->id : 0;
    paletteState = {};
    palette = true;
    recentPalette = false;
    focusEditor(false);
}

storage::Path EditorApp::suggestedSavePath(uint64_t id) const
{
    auto tab = workspace.find(id);
    if (!tab) return {};
    auto name = tab->displayTitle(composition == Layout::Note);
    if (!tab->path.empty() && name == displayName(tab->path)) return tab->path;

    // A content title suggests a filename, never a directory or path.
    for (auto& ch : name) {
        if (uint8_t(ch) < 32 || uint8_t(ch) == 127) ch = ' ';
        else if (std::string_view("/\\:*?\"<>|").find(ch) != std::string_view::npos) ch = '-';
    }
    auto last = name.find_last_not_of(" .");
    name.resize(last == std::string::npos ? 0 : last + 1);
    if (name.empty()) name = tab->title;
    auto extension = tab->path.empty() ? std::string(".md") : utf8(tab->path.extension());
    if (name.size() < extension.size() || name.compare(name.size() - extension.size(), extension.size(), extension) != 0) name += extension;
    return tab->path.empty() ? utf8Path(name) : tab->path.parent_path() / utf8Path(name);
}

void EditorApp::save(uint64_t id, bool saveAs)
{
    auto tab = workspace.find(id);
    if (!tab || tab->busy() || dialog) return;
    if (saveAs || tab->path.empty()) {
        if (chooseFile) {
            dialog = true;
            focusEditor(false);
            chooseFile(true, suggestedSavePath(id), [this, id](const std::vector<std::string>& paths, const std::string& error) { dialogResult(true, id, paths, error); });
        }
    } else if (workspace.save(id) && prompt != Prompt::None) waitingSave = true;
}

void EditorApp::dialogResult(bool saving, uint64_t id, const std::vector<std::string>& paths, const std::string& error)
{
    dialog = false;
    if (!error.empty()) {
        // A failed open dialog falls back to the most recent document of its folder:
        // the files used last come first; a folder never used offers its newest file.
        storage::Path latest;
        if (!saving && !findDirectory.empty()) {
            std::error_code missing;
            for (const auto& path : recent.files) {
                if (std::mismatch(findDirectory.begin(), findDirectory.end(), path.begin(), path.end()).first != findDirectory.end() || !std::filesystem::is_regular_file(path, missing)) continue;
                latest = path;
                break;
            }
            if (latest.empty()) {
                std::filesystem::file_time_type newest;
                for (std::filesystem::directory_iterator entry(findDirectory, missing), end; !missing && entry != end; entry.increment(missing)) {
                    std::error_code unreadable;
                    if (entry->path().filename().native().front() == '.' || !entry->is_regular_file(unreadable)) continue;
                    auto modified = entry->last_write_time(unreadable);
                    if (unreadable || (!latest.empty() && modified <= newest)) continue;
                    latest = entry->path();
                    newest = modified;
                }
            }
        }
        if (latest.empty()) workspace.error = error;
        else activateDocument(workspace.open(latest));
    } else if (!paths.empty()) {
        if (saving) {
            if (workspace.saveAs(id, utf8Path(paths.front())) && prompt != Prompt::None) waitingSave = true;
        } else {
            settings.active = false;
            for (const auto& path : paths)
                workspace.open(utf8Path(path), false);
        }
    }
    focusEditor(prompt == Prompt::None && !palette);
}

void EditorApp::requestClose(uint64_t id)
{
    auto tab = workspace.find(id);
    if (!tab || tab->busy()) return;
    // Another layout holding the document keeps its changes.
    if (!tab->dirty() || tab->layouts & ~(1 << size_t(composition))) {
        workspace.close(id);
        focusEditor(true);
        return;
    }
    prompt = Prompt::Close;
    promptTarget = id;
    focusEditor(false);
}

void EditorApp::requestFilePrompt(Prompt action)
{
    auto tab = target();
    if (!tab) return;
    workspace.error.clear();
    prompt = action;
    promptTarget = tab->id;
    if (action == Prompt::Rename) {
        renameInput = ui::TextInput(utf8(tab->path.filename()));
        renameInput.session.select(0, utf8(tab->path.filename().stem()).size());
    }
    focusEditor(false);
    context.focus(action == Prompt::Rename ? "prompt/name" : "prompt/cancel");
}

void EditorApp::finishFilePrompt()
{
    auto tab = workspace.find(promptTarget);
    if (!tab || waitingSave || workspace.busy()) return;
    auto id = tab->id;
    auto before = tab->path;
    if (prompt == Prompt::Rename) {
        if (!workspace.rename(id, utf8Path(renameInput.value()))) return;
        std::erase(recent.files, before);
        noteBrowser.fileAccessed(before, true);
        workspace.fileAccessed(tab->path, true);
    } else if (prompt == Prompt::Delete) {
        if (!workspace.remove(id)) return;
        std::erase(recent.files, before);
        noteBrowser.fileAccessed(before, true);
        refreshNoteFiles();
        if (workspace.find(id)) waitingSave = true;
        else finishDelete(id);
        return;
    }
    cancelPrompt();
}

void EditorApp::finishDelete(uint64_t id)
{
    favorites.erase(id);
    if (storage::trashAvailable() || workspace.trashed.empty()) {
        cancelPrompt();
        return;
    }
    auto root = recent.rootDirectory(workspace.trashed);
    trashedLocation = displayPath(root.empty() ? workspace.trashed : workspace.trashed.lexically_relative(root.parent_path()));
    prompt = Prompt::Trashed;
    waitingSave = false;
    context.focus("prompt/confirm");
}

void EditorApp::requestCloseFolder()
{
    auto folder = menuFolder;
    workspace.error.clear();
    if (!linkedFolder || !linkedFolder(folder)) {
        forgetFolder(folder);
        return;
    }
    auto unsaved = unsyncedFolder(folder);
    for (const auto& tab : workspace.documents()) {
        if (!inside(folder, tab->path)) continue;
        if (tab->busy()) {
            workspace.error = "Wait for the notes in this folder to finish saving.";
            return;
        }
        unsaved |= tab->dirty();
    }
    promptFolder = folder;
    if (!unsaved) {
        unlink(false);
        return;
    }
    prompt = Prompt::CloseFolder;
    focusEditor(false);
    context.focus("prompt/cancel");
}

void EditorApp::closeFolder(bool save)
{
    workspace.error.clear();
    if (!save) {
        unlink(false);
        return;
    }
    unlinking = true;
    for (const auto& tab : workspace.documents())
        if (inside(promptFolder, tab->path) && tab->dirty()) savingFolder |= workspace.save(tab->id);
    if (!savingFolder) unlinkSaved();
}

void EditorApp::unlinkSaved()
{
    savingFolder = false;
    for (const auto& tab : workspace.documents()) {
        if (inside(promptFolder, tab->path) && tab->dirty() && !tab->persistenceFailed) {
            if (workspace.error.empty()) workspace.error = "Could not save every note in this folder.";
            unlinking = false;
            return;
        }
    }
    unlink(true);
}

void EditorApp::unlink(bool save)
{
    auto folder = promptFolder;
    auto close = [this, folder] {
        std::vector<uint64_t> open;
        for (const auto& tab : workspace.documents()) {
            if (!inside(folder, tab->path)) continue;
            tab->layouts = 0;
            open.push_back(tab->id);
        }
        for (auto id : open)
            workspace.close(id, true);
        forgetFolder(folder);
        if (prompt == Prompt::CloseFolder) cancelPrompt();
    };
    if (save) unlinking = true;
    else close();
    unlinkFolder(folder, save, [this, save, close](std::string error) {
        if (save) unlinking = false;
        if (!error.empty()) workspace.error = std::move(error);
        else if (save) close();
    });
}

void EditorApp::forgetFolder(const storage::Path& folder)
{
    auto selected = collection.compare(0, 7, "folder:") == 0 ? recent.rootDirectory(utf8Path(collection.substr(7))) : storage::Path{};
    recent.removeDirectory(folder);
    if (recent.directories.empty()) folderWorkspace = false;
    if (selected == folder || collection == "folder:" + utf8(folder)) collection = "all";
    collectionOffset = 0;
    noteFileScroll = 0;
    refreshNoteFiles(true);
}

void EditorApp::requestQuit()
{
    if (!menu.empty()) closeMenu();
    if (dialog || workspace.busy()) {
        workspace.error = "Finish the current file operation before closing.";
        return;
    }
    if (session.enabled()) {
        if (checkpointSession(true)) exiting = true;
        return;
    }
    for (const auto& tab : workspace.documents()) {
        if (tab->dirty() && !discarded.count(tab->id)) {
            prompt = Prompt::Quit;
            promptTarget = tab->id;
            palette = false;
            focusEditor(false);
            return;
        }
    }
    exiting = true;
}

void EditorApp::cancelPrompt()
{
    if (auto tab = workspace.find(promptTarget); tab && prompt == Prompt::Conflict) tab->conflicted = false;
    prompt = Prompt::None;
    waitingSave = false;
    discarded.clear();
    focusEditor(true);
}

void EditorApp::finishPrompt(bool discard)
{
    auto tab = workspace.find(promptTarget);
    if (!tab || tab->busy() || (!discard && tab->dirty())) return;
    auto action = prompt;
    prompt = Prompt::None;
    waitingSave = false;
    if (action == Prompt::Close) {
        workspace.close(tab->id, discard);
        focusEditor(true);
    } else if (action == Prompt::Quit) {
        if (discard) discarded.insert(tab->id);
        requestQuit();
    }
}

bool EditorApp::update()
{
    bool changed = workspace.poll() != 0;
    changed |= noteBrowser.poll();
    auto time = now();
    bool polling = time >= nextLayoutPoll;
    // Finding changes encodes the settings and the session, so look with the other polls unless a save is due.
    if (polling || time >= preferenceFile.deadline()) changed |= flushPreferences();
    changed |= session.poll(workspace.persist, workspace.error);
    if (polling || time >= session.deadline()) checkpointSession();
    if (polling) {
        if (themeProfiles.refresh(dark)) {
            applyAppearance();
            changed = true;
        }
        changed |= layoutScript.refresh(composition, layoutScriptState(), true);
        changed |= inputExtensions.poll();
        nextLayoutPoll = time + 200;
    }
    if (waitingSave) {
        auto tab = workspace.find(promptTarget);
        if (prompt == Prompt::Delete && (!tab || !tab->busy())) {
            if (tab) cancelPrompt();
            else finishDelete(promptTarget);
            changed = true;
        } else if (tab && !tab->busy()) {
            waitingSave = false;
            if (!tab->dirty()) finishPrompt(false);
            changed = true;
        }
    }
    if (savingFolder && std::none_of(workspace.documents().begin(), workspace.documents().end(), [this](const auto& tab) { return inside(promptFolder, tab->path) && tab->busy(); })) {
        unlinkSaved();
        changed = true;
    }
    if (prompt == Prompt::None && !dialog && !palette && menu.empty()) {
        for (const auto& document : workspace.documents()) {
            if (!document->conflicted || document->busy()) continue;
            prompt = Prompt::Conflict;
            promptTarget = document->id;
            focusEditor(false);
            context.focus("prompt/cancel");
            changed = true;
            break;
        }
    }
    auto tab = workspace.active();
    if (changed && tab && !tab->loading && prompt == Prompt::None && !palette && !dialog && menu.empty() && context.focused().empty()) focusEditor(true);
    changed |= syncInputExtensions();
    return changed;
}

bool EditorApp::syncInputExtensions()
{
    std::vector<uint64_t> ids;
    for (auto& tab : workspace.documents())
        ids.push_back(tab->id);
    return inputExtensions.observe(ids);
}

int EditorApp::delay() const
{
    auto deadline = nextLayoutPoll;
    deadline = std::min(deadline, preferenceFile.deadline());
    if (!session.busy() && !workspace.busy()) deadline = std::min(deadline, session.deadline());
    auto time = now();
    if (deadline <= time) return 0;
    return int(std::min<uint64_t>(deadline - time, std::numeric_limits<int>::max()));
}

void EditorApp::drawPrompt(ui::Rect viewport)
{
    auto tab = workspace.find(promptTarget);
    auto trashed = prompt == Prompt::Trashed;
    auto closingFolder = prompt == Prompt::CloseFolder;
    if (!tab && !trashed && !closingFolder) {
        cancelPrompt();
        return;
    }
    auto renaming = prompt == Prompt::Rename;
    auto deleting = prompt == Prompt::Delete;
    auto conflict = prompt == Prompt::Conflict;
    context.modal(renaming ? "prompt/name" : trashed          ? "prompt/confirm"
                      : deleting || conflict || closingFolder ? "prompt/cancel"
                                                              : "prompt/save",
                  [this] { if (!waitingSave && !dialog && !unlinking) cancelPrompt(); });
    context.rect(viewport, {0, 0, 0, 150});
    context.control("prompt/backdrop", viewport, {}, true, ui::ControlFlag::None);
    auto panelWidth = renaming || deleting || trashed || closingFolder ? std::min(540.0f, viewport.w - 16) : 540.0f;
    ui::Rect panel{(viewport.w - panelWidth) / 2, (viewport.h - 200) / 2, panelWidth, 200};
    context.rect(panel, theme.surface, theme.radius, theme.border);
    if (trashed) {
        auto contentWidth = panel.w - 44;
        context.text({panel.x + 22, panel.y + 16, contentWidth, 28}, "Moved to Trash", theme.text, 16, true);
        context.text({panel.x + 22, panel.y + 45, contentWidth, 22}, context.elideText(trashedLocation, contentWidth, 12), theme.muted, 12);
        context.text({panel.x + 22, panel.y + 69, contentWidth, 26}, context.elideText("Turn on Show hidden files and folders in Settings to list it.", contentWidth, 12), theme.muted, 12);
        auto buttonWidth = std::min(150.0f, contentWidth);
        ui::button(context, "prompt/confirm", {panel.x + panel.w - 22 - buttonWidth, panel.y + 145, buttonWidth, 34}, "OK", [this] { cancelPrompt(); }, {.style = ui::ButtonStyle::Primary});
        return;
    }
    if (closingFolder) {
        auto contentWidth = panel.w - 44;
        context.text({panel.x + 22, panel.y + 16, contentWidth, 28}, "Save changes to disk?", theme.text, 16, true);
        context.text({panel.x + 22, panel.y + 45, contentWidth, 22}, context.elideText(displayName(promptFolder), contentWidth, 12), theme.muted, 12);
        context.text({panel.x + 22, panel.y + 69, contentWidth, 26}, unlinking ? "Saving..." : "Some notes in this folder have not reached the disk yet.", theme.muted, 12);
        if (!workspace.error.empty()) context.text({panel.x + 22, panel.y + 103, contentWidth, 26}, context.elideText(workspace.error, contentWidth, 11), theme.danger, 11);
        auto buttonWidth = std::min(150.0f, (contentWidth - 16) / 3);
        promptSave = {panel.x + panel.w - 22 - buttonWidth * 3 - 16, panel.y + 145, buttonWidth, 34};
        promptDiscard = {promptSave.x + buttonWidth + 8, promptSave.y, buttonWidth, 34};
        promptCancel = {promptDiscard.x + buttonWidth + 8, promptSave.y, buttonWidth, 34};
        ui::button(context, "prompt/save", promptSave, "Save to Disk", [this] { closeFolder(true); }, {.style = ui::ButtonStyle::Primary, .enabled = !unlinking});
        ui::button(context, "prompt/discard", promptDiscard, "Discard", [this] { closeFolder(false); }, {.enabled = !unlinking});
        ui::button(context, "prompt/cancel", promptCancel, "Cancel", [this] { cancelPrompt(); }, {.enabled = !unlinking});
        return;
    }
    if (renaming || deleting) {
        auto contentWidth = panel.w - 44;
        auto heading = renaming ? "Rename file" : (workspace.useTrash ? "Move file to Trash?" : "Permanently delete file?");
        context.text({panel.x + 22, panel.y + 16, contentWidth, 28}, heading, deleting ? theme.danger : theme.text, 16, true);
        context.text({panel.x + 22, panel.y + 45, contentWidth, 22}, context.elideText(displayPath(tab->path.parent_path().filename() / tab->path.filename()), contentWidth, 12), theme.muted, 12);
        auto enabled = !waitingSave && !workspace.busy();
        if (renaming) {
            ui::textField(context, "prompt/name", {panel.x + 22, panel.y + 69, contentWidth, 32}, renameInput, "New filename", enabled, [this](ui::Key key) {
                if (key != ui::Key::Enter) return false;
                finishFilePrompt();
                return true;
            });
        } else if (tab->dirty() || waitingSave) {
            context.text({panel.x + 22, panel.y + 69, contentWidth, 26}, waitingSave ? "Deleting..." : "Unsaved changes will be discarded.", theme.danger, 12);
        }
        if (!workspace.error.empty()) context.text({panel.x + 22, panel.y + 103, contentWidth, 26}, workspace.error, theme.danger, 11);
        auto buttonWidth = std::min(150.0f, (contentWidth - 8) / 2);
        auto confirmX = panel.x + panel.w - 22 - buttonWidth;
        ui::button(context, "prompt/cancel", {confirmX - 8 - buttonWidth, panel.y + 145, buttonWidth, 34}, "Cancel", [this] { cancelPrompt(); }, {.enabled = !waitingSave});
        ui::button(context, "prompt/confirm", {confirmX, panel.y + 145, buttonWidth, 34}, renaming ? "Rename" : (workspace.useTrash ? "Move to Trash" : "Delete"), [this] { finishFilePrompt(); },
                   {.style = renaming ? ui::ButtonStyle::Primary : ui::ButtonStyle::Default, .enabled = enabled});
        return;
    }
    if (conflict) {
        bool removed = false;
#ifdef __EMSCRIPTEN__
        removed = browserRemoved(tab->path);
#endif
        auto contentWidth = panel.w - 44;
        context.text({panel.x + 22, panel.y + 16, contentWidth, 28}, removed ? "File removed from disk" : "File changed on disk", theme.text, 16, true);
        context.text({panel.x + 22, panel.y + 45, contentWidth, 22}, context.elideText(displayPath(tab->path), contentWidth, 12), theme.muted, 12);
        context.text({panel.x + 22, panel.y + 69, contentWidth, 44}, removed ? "Recreate the file or save your changes under another name." : "Overwrite it with your version, or reload it and discard your changes.", theme.muted, 12);
        auto buttonWidth = std::min(150.0f, (contentWidth - 16) / 3);
        bool enabled = !tab->busy();
        auto finish = [this, removed](bool replace) {
            auto id = promptTarget;
            prompt = Prompt::None;
            if (replace) workspace.overwrite(id);
            else if (removed) {
                if (auto tab = workspace.find(id)) tab->conflicted = false;
                save(id, true);
            } else workspace.reload(id);
            focusEditor(!dialog);
        };
        promptSave = {panel.x + panel.w - 22 - buttonWidth * 3 - 16, panel.y + 145, buttonWidth, 34};
        promptDiscard = {promptSave.x + buttonWidth + 8, promptSave.y, buttonWidth, 34};
        promptCancel = {promptDiscard.x + buttonWidth + 8, promptSave.y, buttonWidth, 34};
        ui::button(context, "prompt/overwrite", promptSave, removed ? "Recreate" : "Overwrite", [finish] { finish(true); }, {.style = ui::ButtonStyle::Primary, .enabled = enabled});
        ui::button(context, "prompt/reload", promptDiscard, removed ? "Save As..." : "Reload from disk", [finish] { finish(false); }, {.enabled = enabled});
        ui::button(context, "prompt/cancel", promptCancel, "Cancel", [this] { cancelPrompt(); }, {.enabled = enabled});
        return;
    }
    context.text({panel.x + 22, panel.y + 16, 496, 34}, "Save changes to " + tab->displayTitle(composition == Layout::Note) + "?", theme.text, 16, true);
    context.text({panel.x + 22, panel.y + 57, 496, 44}, waitingSave ? "Saving..." : "Keep your changes, discard them, or continue editing.", theme.muted, 12);
    if (!workspace.error.empty()) context.text({panel.x + 22, panel.y + 101, 496, 26}, workspace.error, theme.danger, 10);
    promptSave = {panel.x + 22, panel.y + 145, 150, 34};
    promptDiscard = {panel.x + 194, panel.y + 145, 150, 34};
    promptCancel = {panel.x + 366, panel.y + 145, 150, 34};
    bool enabled = !waitingSave && !dialog && !tab->busy();
    ui::button(context, "prompt/save", promptSave, "Save", [this] { save(promptTarget); }, {.style = ui::ButtonStyle::Primary, .enabled = enabled});
    ui::button(context, "prompt/discard", promptDiscard, "Discard", [this] { finishPrompt(true); }, {.enabled = enabled});
    ui::button(context, "prompt/cancel", promptCancel, "Cancel", [this] { cancelPrompt(); }, {.enabled = enabled});
}

std::string EditorApp::title() const
{
    if (settings.active) return "Settings — ThorNote";
    auto tab = visibleDocument();
    return tab ? tab->label(composition == Layout::Note) + " — ThorNote" : "ThorNote";
}

bool EditorApp::editorAt(float x, float y) const
{
    auto tab = visibleDocument();
    return menu.empty() && !palette && prompt == Prompt::None && !dialog && tab && !tab->loading && editorBounds.contains(x, y);
}

}  // namespace tn
