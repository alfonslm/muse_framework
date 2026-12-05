/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * FontDaw
 * The notation-first DAW
 *
 * Copyright (C) 2026 FontDaw contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "global/io/path.h"
#include "global/types/retval.h"
#include "global/types/val.h"
#include "rcommand/icommandsregister.h"

#include "../ishortcutsconfiguration.h"
#include "../shortcutstypes.h"

//! FontDaw (shortcut work order v2, A2): FontDaw's additions to shortcuts v2's presets, kept in this
//! file so upstream's files carry only one-line hooks (upstream has announced its own user
//! presets; a later merge then touches little). Plain functions, unit-tested on their own.
//!
//! Terms: a *built-in* preset is listed in shortcuts.cfg ("command_shortcuts_presets"); a *user*
//! preset is made with "Save as…" and lives in <user data>/shortcuts/presets/.
namespace muse::shortcuts::fontdaw {
//! User preset ids start with this, so they never equal a built-in id or the base names
//! "shortcuts" / "shortcuts_mac" (architecture check of #272, change 3).
inline constexpr const char* USER_PRESET_PREFIX = "user-";
inline constexpr int USER_PRESET_FILE_VERSION = 1;
inline constexpr size_t USER_PRESET_TITLE_MAX = 64;

bool isUserPresetId(const std::string& id);

//! "command_shortcuts_presets" entries: a string is upstream's form ({id = it}, the title then
//! comes from upstream's presetTitle()); an object is {"id", "title", "group", "complete"}.
//! "command_shortcuts_hide_base": true hides the bare base from presetInfos() (for A3).
std::vector<PresetInfo> parseBuiltInPresets(const ValList& entries);

//! A user preset file (one file holds the preset and the user's later edits to it, change 4):
//!   { "version": 1, "title": "…", "parent": "<built-in id>", "shortcuts": [ <upstream's array> ] }
//! "shortcuts" is a diff on the parent's resolved list. The file is untrusted input.
struct UserPresetFile {
    int version = USER_PRESET_FILE_VERSION;
    std::string title;
    std::string parent;
    ShortcutList shortcuts;
};

//! Reads and checks a user preset file. Fails (and the caller falls back to the base, keeping the
//! file) when: the file is missing or not JSON; version is newer than USER_PRESET_FILE_VERSION; the
//! parent is not a built-in id; the title is empty or longer than USER_PRESET_TITLE_MAX after
//! trimming (titles are untrusted: shown as plain text only).
RetVal<UserPresetFile> readUserPreset(const io::path_t& path, const std::vector<std::string>& builtInIds);
Ret writeUserPreset(const io::path_t& path, const UserPresetFile& file);

//! A unique id for a new user preset: USER_PRESET_PREFIX + a file-safe form of the title, with a
//! number added if taken.
std::string makeUserPresetId(const std::string& title, const std::vector<std::string>& takenIds);

//! A title as stored: trimmed; empty if it is empty, longer than USER_PRESET_TITLE_MAX, or contains a
//! control character, '<' or '>' (FD-266: Preferences shows a title in a label that renders HTML as
//! rich text, so a tag would show as a link or markup; titles are refused, not escaped, because an
//! escaped '&' would show as "&amp;"). readUserPreset() applies it too, so a hand-made file with such
//! a title is rejected like any other malformed file.
std::string validTitle(const std::string& title);

// Helpers for the register's one-line hooks (step 5)
std::vector<std::string> builtInIds(const IShortcutsConfiguration& config);
io::path_t userPresetPath(const IShortcutsConfiguration& config, const std::string& id);
//! The preset whose keys the defaults take: a user preset's parent ("" if its file or parent is
//! unusable: the base, and the file is kept), any other name as it is.
std::string presetToApply(const std::string& presetName, const IShortcutsConfiguration& config);
//! The user preset's own keys (its diff on the parent), for the register's user list.
bool readUserPresetShortcuts(ShortcutList& shortcuts, const io::path_t& path, const IShortcutsConfiguration& config);
//! Writes \p shortcuts into an existing, valid user preset file, keeping its title and parent; an
//! empty list is written as an empty "shortcuts" (the preset stays, back to its parent).
Ret writeUserPresetShortcuts(const io::path_t& path, const ShortcutList& shortcuts, const IShortcutsConfiguration& config);
//! The user presets in userPresetsDirPath() that read correctly, sorted by title.
std::vector<PresetInfo> listUserPresets(const IShortcutsConfiguration& config);

//! FontDaw (FD-256): the commands that `list` holds more than once (in different scopes). Such a
//! command is identified by (command, scope), any other by command alone.
std::set<rcommand::Command> multiScopeCommands(const ShortcutList& list);

//! Complete built-in presets (architecture check of #246, M1): keep rows, scopes and auto-repeat of
//! `defaults` (base + platform), drop all their sequences, then apply `preset`.
//! FontDaw (FD-256): a command `defaults` list once is matched by command alone; one they list
//! more than once (in different scopes) is matched by (command, scope), and an entry whose scope
//! matches none of its rows is appended as the preset writes it.
void applyCompletePreset(ShortcutList& defaults, const ShortcutList& preset);

//! Whether \p presetId is a built-in preset marked "complete" in \p builtIns.
bool isCompletePreset(const std::string& presetId, const std::vector<PresetInfo>& builtIns);

//! "A preset's scope wins" (choice 4): before upstream's mergeShortcuts() applies a built-in preset,
//! move each base command the preset lists under another (non-empty) scope into that scope. The
//! merge then keeps it there, and its same-scope clash rule works on the new scope, whatever the
//! order of entries in either file.
//! FontDaw (FD-256): only a command the base lists once is moved; one listed in more than one scope
//! (upstream's set-duration) stays in its scopes, as the rows are per scope.
void movePresetScopes(ShortcutList& base, const ShortcutList& preset);

//! Renames (change: in memory, on read): old command URI -> new, from the app's cfg
//! ("command_renames"). Applied to every user list as it is read; files are rewritten only by a
//! later save.
//! FontDaw (FD-256, FD-262): if the list already holds a row for the new command and that row has
//! keys, it wins and the old entry is dropped, not renamed into a second row. If every such row has
//! no sequences, the old entry takes over: the empty row(s) are removed and the old entry is renamed,
//! keeping its keys and scope. The empty row is a by-product of the same-scope clash rule in a save
//! made after the rename (the new default row lost its key to the old, unknown command's entry), so
//! the user's keys are on the old entry and dropping it would lose them.
//! The comparison is by command only, which is right only for a target that the defaults list in one
//! scope. Renames to a command listed in several scopes (upstream's set-duration/* tab rows) are not
//! supported yet and must not be put in command_renames.
void applyRenames(ShortcutList& shortcuts, const std::map<std::string, std::string>& renames);

//! Built-in files only (change 1): drop entries whose command is not registered or empty (the null
//! CommandInfo has availability All, so "registered" is tested by the command itself). User files
//! keep such entries (an extension may register later, and updateShortcuts() rewrites the file
//! from memory); the list model hides them.
//! command://none (rcommand::NONE_COMMAND) is kept without a warning: it says "this key does nothing",
//! and mergeShortcuts() treats it specially (it does not take part in the clash rule), so a complete
//! layout (FontDaw A3) may need it to clear a base key.
void dropUnregistered(ShortcutList& shortcuts, const rcommand::ICommandsRegister& commands);

//! Whether \p command is non-empty and known to the commands register (its CommandInfo names it).
bool isRegistered(const rcommand::Command& command, const rcommand::ICommandsRegister& commands);
}
