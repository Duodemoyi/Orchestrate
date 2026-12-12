#pragma once

#include <array>

// The persisted pages deliberately have one stable mapping shared by the
// sidebar, page stack, shortcuts and update entry points.
enum class WorkspacePage {
    Home,
    Projects,
    Tools,
    Clipboard,
    Settings
};

inline constexpr std::array<WorkspacePage, 5> WorkspacePageOrder {
    WorkspacePage::Home,
    WorkspacePage::Projects,
    WorkspacePage::Tools,
    WorkspacePage::Clipboard,
    WorkspacePage::Settings
};

constexpr int workspacePageIndex(WorkspacePage page)
{
    for (int index = 0; index < static_cast<int>(WorkspacePageOrder.size()); ++index) {
        if (WorkspacePageOrder[static_cast<std::size_t>(index)] == page) return index;
    }
    return -1;
}