/************************************************************************
 *
 *  WinMR - Code Highlighting
 *
 *  FILE:      highlight.h
 *
 *  PURPOSE:   Splits the text of a fenced code block into coloured runs
 *             (keywords, strings, comments, numbers ...) for the common
 *             languages named after the opening fence. It is a lexer, not a
 *             parser: good enough to read code, and it never fails; a
 *             language it does not know comes back as one plain run.
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#pragma once

#include <string_view>
#include <vector>

namespace winmr {

enum class Token { Plain, Keyword, String, Comment, Number, Function, Type, Added, Removed };

struct Span {
  size_t length;
  Token token;
};

// The spans cover `code` exactly, in order. `language` is the fence's info
// word ("cpp", "Python", "ps1" ...), matched without regard to case.
std::vector<Span> Highlight(std::wstring_view language, std::wstring_view code);

} // namespace winmr
