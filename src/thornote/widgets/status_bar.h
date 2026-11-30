#pragma once

#include <thornote/documents/workspace.h>
#include <ui/ui.h>
#include <string_view>

namespace tn
{
// The status line: an error when there is one, otherwise the state of the document and its caret.
// saved names where a saved document lives, shown once it has no unsaved changes.
void drawStatusBar(ui::Context&, ui::Rect, std::string_view error, bool settings, DocumentTab*, std::string_view saved);
}  // namespace tn
