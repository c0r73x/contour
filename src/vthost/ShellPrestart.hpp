// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// `ShellPrestart` — whether a daemon starts a shell before the window that will show it asks for one.

#include <cstdint>

namespace vthost
{

/// Whether the host keeps a shell started ahead of the next new workspace (`daemon.prestart_shell`).
///
/// A new window then shows a shell that has read its startup files already, instead of waiting for a
/// fresh one to. The spare runs exactly what that workspace's first shell would — the default profile's
/// shell, in its default directory, told the workspace, tab and pane it will be — so a window that asks
/// for anything else (another profile, a directory, a command) gets a fresh shell, as without one.
enum class ShellPrestart : uint8_t
{
    Off = 0,       ///< Every shell is spawned when its pane is made.
    NextWorkspace, ///< One shell waits for the next new workspace, and is replaced once it is taken.
};

} // namespace vthost
