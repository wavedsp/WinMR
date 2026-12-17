/************************************************************************
 *
 *  WinMR - Emoji Shortcodes
 *
 *  FILE:      emoji.h
 *
 *  PURPOSE:   GitHub style :shortcode: emoji, for the few hundred names
 *             people actually type in READMEs and notes.
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#pragma once

#include <string>
#include <string_view>

namespace winmr {

// The emoji for a shortcode name without its colons ("rocket"), or an empty
// view when the name is not known.
std::wstring_view Emoji(std::wstring_view name);

// Replaces every known :name: in `text`; unknown names and anything that
// only looks like one (a time such as 10:30:00) stay as they are.
std::wstring ReplaceEmoji(std::wstring_view text);

} // namespace winmr
