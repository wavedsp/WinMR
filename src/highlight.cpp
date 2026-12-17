/************************************************************************
 *
 *  WinMR - Code Highlighting
 *
 *  FILE:      highlight.cpp
 *
 *  PURPOSE:   A table of language rules and one small lexer that applies
 *             them. Each language says how its comments and strings look
 *             and lists its keywords; a few switches cover the rest
 *             ($variables, @decorators, #directives, markup tags, YAML and
 *             INI keys). Diffs are coloured line by line.
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#include "highlight.h"

#include <algorithm>
#include <cwctype>
#include <string>
#include <unordered_set>

namespace winmr {

namespace {

struct Language {
  std::wstring_view names;          // space separated fence names
  std::wstring_view lineComment;    // "" when the language has none
  std::wstring_view lineComment2;
  std::wstring_view blockOpen;
  std::wstring_view blockClose;
  std::wstring_view quotes;         // characters that open a string
  wchar_t escape = L'\\';           // 0 when strings have no escape character
  bool ignoreCase = false;          // keywords match in any case
  bool variables = false;           // $name is a variable
  bool decorators = false;          // @name is a decorator or directive
  bool directives = false;          // # at the start of a line (C preprocessor)
  bool capitalTypes = false;        // Capitalised names are types
  bool dashedNames = false;         // Verb-Noun names are commands (PowerShell)
  bool markup = false;              // <tag attribute="value"> (XML, HTML)
  bool keys = false;                // "key:" at the start of a line (YAML)
  bool sections = false;            // [section] and "key =" lines (INI, TOML)
  bool tripleQuotes = false;        // """ and ''' strings (Python)
  std::wstring_view keywords;       // space separated
};

const Language Languages[] = {
  {L"c cpp c++ cc cxx h hpp hxx hh ino cuda", L"//", L"", L"/*", L"*/", L"\"'", L'\\', false, false, false, true, false,
   false, false, false, false, false,
   L"if else for while do switch case default break continue return goto try catch throw true false NULL "
   L"nullptr new delete this const constexpr consteval constinit static extern inline volatile mutable "
   L"auto void bool char wchar_t char8_t char16_t char32_t short int long float double signed unsigned "
   L"struct class union enum namespace using typedef typename template public private protected "
   L"virtual override final friend operator sizeof alignof decltype noexcept static_cast dynamic_cast "
   L"const_cast reinterpret_cast static_assert concept requires co_await co_return co_yield export module import"},
  {L"cs csharp c# cake", L"//", L"", L"/*", L"*/", L"\"'", L'\\', false, false, false, true, true,
   false, false, false, false, false,
   L"if else for foreach while do switch case default break continue return goto try catch finally throw "
   L"true false null new this base const static readonly void bool byte sbyte char short ushort int uint "
   L"long ulong float double decimal string object dynamic var class struct record interface enum "
   L"namespace using public private protected internal sealed abstract virtual override async await "
   L"in out ref params is as typeof sizeof nameof lock yield get set init value where event delegate "
   L"operator implicit explicit checked unchecked fixed unsafe stackalloc partial required with"},
  {L"java kotlin kt scala groovy gradle", L"//", L"", L"/*", L"*/", L"\"'", L'\\', false, false, true, false, true,
   false, false, false, false, false,
   L"if else for while do switch case default break continue return try catch finally throw throws "
   L"true false null new this super const static final void boolean byte char short int long float "
   L"double class interface enum extends implements package import public private protected abstract "
   L"synchronized volatile transient native instanceof var val fun object when is in out data sealed "
   L"open override companion lateinit def"},
  {L"js javascript jsx mjs cjs ts typescript tsx node", L"//", L"", L"/*", L"*/", L"\"'`", L'\\', false, false,
   true, false, true, false, false, false, false, false,
   L"if else for while do switch case default break continue return try catch finally throw "
   L"true false null undefined new this super const let var function class extends import export from "
   L"as async await yield typeof instanceof in of delete void static get set interface type enum "
   L"implements private public protected readonly declare namespace keyof infer any unknown never "
   L"string number boolean symbol bigint object"},
  {L"json jsonc json5 geojson webmanifest", L"//", L"", L"/*", L"*/", L"\"", L'\\', false, false, false, false,
   false, false, false, false, false, false, L"true false null"},
  {L"py python python3 py3 gyp", L"#", L"", L"", L"", L"\"'", L'\\', false, false, true, false, true,
   false, false, false, false, true,
   L"if elif else for while break continue return pass try except finally raise with as def class "
   L"lambda yield import from global nonlocal assert del in is not and or True False None async await "
   L"match case self print"},
  {L"ps1 powershell pwsh ps psm1 psd1 posh", L"#", L"", L"<#", L"#>", L"\"'", L'`', true, true, false, false,
   false, true, false, false, false, false,
   L"if elseif else for foreach while do until switch break continue return try catch finally throw "
   L"trap function filter param begin process end class enum using in exit -eq -ne -gt -ge -lt -le "
   L"-like -notlike -match -notmatch -contains -notcontains -in -notin -and -or -not -is -isnot -replace "
   L"-split -join $true $false $null"},
  {L"sh bash shell zsh ksh console shellsession terminal", L"#", L"", L"", L"", L"\"'", L'\\', false, true, false,
   false, false, false, false, false, false, false,
   L"if then else elif fi for in do done while until case esac function return break continue "
   L"export local readonly declare set unset shift source alias echo exit true false sudo cd"},
  {L"bat cmd batch", L"rem ", L"::", L"", L"", L"\"", 0, true, false, false, false, false,
   false, false, false, false, false,
   L"if else for in do goto call set setlocal endlocal echo exit not exist defined errorlevel off on"},
  {L"rs rust", L"//", L"", L"/*", L"*/", L"\"", L'\\', false, false, false, false, true,
   false, false, false, false, false,
   L"if else for while loop match break continue return fn let mut const static struct enum impl "
   L"trait type where pub crate mod use self Self super as in ref move async await dyn unsafe extern "
   L"true false i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize f32 f64 bool char str"},
  {L"go golang", L"//", L"", L"/*", L"*/", L"\"'`", L'\\', false, false, false, false, false,
   false, false, false, false, false,
   L"if else for range switch case default break continue return goto fallthrough func var const "
   L"type struct interface map chan package import go defer select true false nil iota "
   L"int int8 int16 int32 int64 uint uint8 uint16 uint32 uint64 uintptr float32 float64 string bool "
   L"byte rune error any"},
  {L"swift", L"//", L"", L"/*", L"*/", L"\"", L'\\', false, false, true, false, true,
   false, false, false, false, false,
   L"if else for in while repeat switch case default break continue return guard defer do try catch "
   L"throw throws func let var class struct enum protocol extension import init deinit self super "
   L"true false nil public private internal fileprivate open static override mutating async await"},
  {L"sql mysql psql postgresql postgres tsql plsql sqlite kql kusto", L"--", L"//", L"/*", L"*/", L"'\"", 0, true,
   false, false, false, false, false, false, false, false, false,
   L"select from where and or not in is null like between join inner left right outer full cross on "
   L"as group by order having limit offset union all distinct insert into values update set delete "
   L"create table view index drop alter add column primary key foreign references default case when "
   L"then else end exists top with asc desc count sum avg min max true false declare begin commit "
   L"rollback procedure function returns return int integer varchar nvarchar text date datetime "
   L"project extend summarize take sort let render"},
  {L"yaml yml", L"#", L"", L"", L"", L"\"'", L'\\', false, false, false, false, false,
   false, false, true, false, false, L"true false null yes no on off"},
  {L"ini toml cfg conf properties editorconfig gitconfig reg", L"#", L";", L"", L"", L"\"'", L'\\', false, false,
   false, false, false, false, false, false, true, false, L"true false"},
  {L"xml html htm xhtml svg xaml xsl xslt plist csproj vcxproj props targets resx vue", L"", L"", L"<!--", L"-->",
   L"\"'", 0, false, false, false, false, false, false, true, false, false, false, L""},
  {L"css scss less sass", L"", L"", L"/*", L"*/", L"\"'", L'\\', false, false, true, false, false,
   false, false, false, false, false, L"important inherit initial none auto"},
  {L"cmake", L"#", L"", L"", L"", L"\"", L'\\', true, true, false, false, false, false, false, false, false, false,
   L"if elseif else endif foreach endforeach while endwhile function endfunction macro endmacro "
   L"set unset option project add_executable add_library target_link_libraries include message return"},
  {L"lua", L"--", L"", L"--[[", L"]]", L"\"'", L'\\', false, false, false, false, false,
   false, false, false, false, false,
   L"if then else elseif end for in do while repeat until function local return break and or not "
   L"true false nil"},
  {L"rb ruby", L"#", L"", L"", L"", L"\"'", L'\\', false, false, false, false, true,
   false, false, false, false, false,
   L"if elsif else unless case when while until for in do end def class module return yield begin "
   L"rescue ensure raise self nil true false and or not require include attr_accessor"},
  {L"php", L"//", L"#", L"/*", L"*/", L"\"'", L'\\', true, true, false, false, false,
   false, false, false, false, false,
   L"if else elseif for foreach while do switch case default break continue return try catch finally "
   L"throw function class interface trait extends implements new public private protected static "
   L"const echo array true false null namespace use as"},
};

bool Contains(std::wstring_view list, std::wstring_view word) {
  for (size_t start = 0; start < list.size();) {
    auto end = list.find(L' ', start);
    if (end == std::wstring_view::npos) end = list.size();
    if (list.substr(start, end - start) == word) return true;
    start = end + 1;
  }
  return false;
}

std::wstring Lower(std::wstring_view text) {
  std::wstring result(text);
  std::transform(result.begin(), result.end(), result.begin(), [](wchar_t ch) {
    return static_cast<wchar_t>(towlower(ch));
  });
  return result;
}

bool Word(wchar_t ch) { return iswalnum(ch) || ch == L'_'; }

// Collects spans, merging neighbours of the same kind.
class Output {
public:
  std::vector<Span> spans;
  void Add(size_t length, Token token) {
    if (!length) return;
    if (!spans.empty() && spans.back().token == token) spans.back().length += length;
    else spans.push_back({length, token});
  }
};

std::vector<Span> Diff(std::wstring_view code) {
  Output output;
  for (size_t start = 0; start < code.size();) {
    auto end = code.find(L'\n', start);
    end = end == std::wstring_view::npos ? code.size() : end + 1;
    const auto line = code.substr(start, end - start);
    Token token = Token::Plain;
    if (line.starts_with(L"+++") || line.starts_with(L"---") || line.starts_with(L"diff ") ||
      line.starts_with(L"index ")) token = Token::Comment;
    else if (line.starts_with(L"+")) token = Token::Added;
    else if (line.starts_with(L"-")) token = Token::Removed;
    else if (line.starts_with(L"@@")) token = Token::Type;
    output.Add(line.size(), token);
    start = end;
  }
  return output.spans;
}

class Lexer {
public:
  Lexer(const Language& language, std::wstring_view code) : rules(language), text(code) {
    for (size_t start = 0; start < rules.keywords.size();) {
      auto end = rules.keywords.find(L' ', start);
      if (end == std::wstring_view::npos) end = rules.keywords.size();
      const auto word = rules.keywords.substr(start, end - start);
      keywords.insert(rules.ignoreCase ? Lower(word) : std::wstring(word));
      start = end + 1;
    }
  }

  std::vector<Span> Run() {
    while (at < text.size()) Step();
    return output.spans;
  }

private:
  const Language& rules;
  std::wstring_view text;
  std::unordered_set<std::wstring> keywords;
  Output output;
  size_t at = 0;
  bool inTag = false;

  wchar_t Peek(size_t offset = 0) const { return at + offset < text.size() ? text[at + offset] : L'\0'; }
  bool LineStart() const {
    for (size_t i = at; i > 0; --i) {
      const wchar_t ch = text[i - 1];
      if (ch == L'\n') return true;
      if (ch != L' ' && ch != L'\t') return false;
    }
    return true;
  }
  bool StartsWith(std::wstring_view token) const {
    if (token.empty() || text.size() - at < token.size()) return false;
    const auto here = text.substr(at, token.size());
    return rules.ignoreCase ? Lower(here) == token : here == token;
  }
  size_t LineEnd() const {
    const auto end = text.find(L'\n', at);
    return end == std::wstring_view::npos ? text.size() : end;
  }
  void Take(size_t end, Token token) {
    output.Add(end - at, token);
    at = end;
  }
  bool KeywordAt(std::wstring_view word) const {
    return keywords.contains(rules.ignoreCase ? Lower(word) : std::wstring(word));
  }

  // A line comment marker counts only where it cannot be part of a word, a
  // variable ($#) or a URL (http://#).
  bool LineComment(std::wstring_view marker) const {
    if (!StartsWith(marker)) return false;
    if (marker == L"#" && at > 0 && (Word(text[at - 1]) || text[at - 1] == L'$' || text[at - 1] == L'{')) return false;
    if (marker == L"rem " && !LineStart()) return false;
    return true;
  }

  void String(wchar_t quote) {
    const bool triple = rules.tripleQuotes && Peek(1) == quote && Peek(2) == quote;
    const bool multiline = triple || quote == L'`';
    size_t end = at + (triple ? 3 : 1);
    while (end < text.size()) {
      const wchar_t ch = text[end];
      if (rules.escape && ch == rules.escape && !(rules.escape == L'`' && quote == L'`')) {
        end += 2;
        continue;
      }
      if (ch == L'\n' && !multiline) break;
      if (triple) {
        if (ch == quote && text.substr(end, 3) == std::wstring(3, quote)) {
          end += 3;
          break;
        }
      } else if (ch == quote) {
        ++end;
        break;
      }
      ++end;
    }
    Take(std::min(end, text.size()), Token::String);
  }

  void Markup() {
    const wchar_t ch = Peek();
    if (!inTag && ch == L'<' && (iswalpha(Peek(1)) || Peek(1) == L'/' || Peek(1) == L'?' || Peek(1) == L'!')) {
      size_t end = at + 1;
      while (end < text.size() && (text[end] == L'/' || text[end] == L'?' || text[end] == L'!')) ++end;
      while (end < text.size() && (Word(text[end]) || text[end] == L'-' || text[end] == L':' || text[end] == L'.')) ++end;
      Take(end, Token::Keyword);
      inTag = true;
      return;
    }
    if (inTag) {
      if (ch == L'>' || (ch == L'/' && Peek(1) == L'>') || (ch == L'?' && Peek(1) == L'>')) {
        Take(at + (ch == L'>' ? 1 : 2), Token::Keyword);
        inTag = false;
        return;
      }
      if (ch == L'"' || ch == L'\'') { String(ch); return; }
      if (Word(ch)) {
        size_t end = at;
        while (end < text.size() && (Word(text[end]) || text[end] == L'-' || text[end] == L':' || text[end] == L'.')) ++end;
        Take(end, Token::Type);
        return;
      }
      Take(at + 1, Token::Plain);
      return;
    }
    if (ch == L'&') {
      size_t end = at + 1;
      while (end < text.size() && end - at < 12 && (Word(text[end]) || text[end] == L'#')) ++end;
      if (end < text.size() && text[end] == L';') {
        Take(end + 1, Token::Number);
        return;
      }
    }
    Take(at + 1, Token::Plain);
  }

  // "key:" in YAML, "key =" and "[section]" in INI and TOML.
  bool Key() {
    if (!LineStart()) return false;
    const auto end = LineEnd();
    if (rules.sections && Peek() == L'[') {
      Take(end, Token::Type);
      return true;
    }
    size_t at2 = at;
    if (rules.keys && Peek() == L'-' && Peek(1) == L' ') at2 += 2;
    size_t stop = at2;
    while (stop < end && text[stop] != (rules.keys ? L':' : L'=') && text[stop] != L'#' && text[stop] != L'"' &&
      text[stop] != L'\'') ++stop;
    if (stop == at2 || stop >= end || text[stop] == L'#' || text[stop] == L'"' || text[stop] == L'\'') return false;
    if (rules.keys && stop + 1 < end && text[stop + 1] != L' ' && text[stop + 1] != L'\t') return false;
    Take(at2, Token::Plain);
    size_t keyEnd = stop;
    while (keyEnd > at && (text[keyEnd - 1] == L' ' || text[keyEnd - 1] == L'\t')) --keyEnd;
    Take(keyEnd, Token::Type);
    return true;
  }

  void Step() {
    const wchar_t ch = Peek();
    if (!rules.blockOpen.empty() && StartsWith(rules.blockOpen)) {
      const auto close = text.find(rules.blockClose, at + rules.blockOpen.size());
      Take(close == std::wstring_view::npos ? text.size() : close + rules.blockClose.size(), Token::Comment);
      return;
    }
    if (!rules.lineComment.empty() && LineComment(rules.lineComment)) { Take(LineEnd(), Token::Comment); return; }
    if (!rules.lineComment2.empty() && LineComment(rules.lineComment2)) { Take(LineEnd(), Token::Comment); return; }
    if (rules.markup) { Markup(); return; }
    if ((rules.keys || rules.sections) && Key()) return;
    if (rules.quotes.find(ch) != std::wstring_view::npos) {
      // An apostrophe inside a word ("don't", Rust's 'a lifetimes aside) is not a string.
      if (ch != L'\'' || at == 0 || !Word(text[at - 1])) { String(ch); return; }
    }
    if (rules.directives && ch == L'#' && LineStart()) {
      size_t end = at + 1;
      while (end < text.size() && (text[end] == L' ' || text[end] == L'\t')) ++end;
      while (end < text.size() && Word(text[end])) ++end;
      Take(end, Token::Keyword);
      return;
    }
    if (rules.variables && ch == L'$' && (Word(Peek(1)) || Peek(1) == L'{' || Peek(1) == L'(')) {
      size_t end = at + 1;
      if (text[end] == L'{') {
        const auto close = text.find(L'}', end);
        end = close == std::wstring_view::npos || close > LineEnd() ? end + 1 : close + 1;
      } else if (text[end] == L'(') ++end;
      else while (end < text.size() && (Word(text[end]) || text[end] == L':')) ++end;
      const auto word = text.substr(at, end - at);
      Take(end, KeywordAt(word) ? Token::Keyword : Token::Type);
      return;
    }
    if (rules.decorators && ch == L'@' && (iswalpha(Peek(1)) || Peek(1) == L'_')) {
      size_t end = at + 1;
      while (end < text.size() && (Word(text[end]) || text[end] == L'.' || text[end] == L'-')) ++end;
      Take(end, Token::Function);
      return;
    }
    if (rules.dashedNames && ch == L'-' && iswalpha(Peek(1)) && (at == 0 || !Word(text[at - 1]))) {
      size_t end = at + 1;
      while (end < text.size() && Word(text[end])) ++end;
      const auto word = text.substr(at, end - at);
      Take(end, KeywordAt(word) ? Token::Keyword : Token::Type);
      return;
    }
    if (iswdigit(ch) && (at == 0 || !Word(text[at - 1]))) {
      size_t end = at + 1;
      while (end < text.size() && (Word(text[end]) || (text[end] == L'.' && end + 1 < text.size() && iswdigit(text[end + 1]))))
        ++end;
      Take(end, Token::Number);
      return;
    }
    if (iswalpha(ch) || ch == L'_') {
      size_t end = at + 1;
      while (end < text.size() && Word(text[end])) ++end;
      // Get-ChildItem, Set-Location: one name with its dashes.
      bool dashed = false;
      while (rules.dashedNames && end + 1 < text.size() && text[end] == L'-' && iswalpha(text[end + 1])) {
        dashed = true;
        ++end;
        while (end < text.size() && Word(text[end])) ++end;
      }
      const auto word = text.substr(at, end - at);
      size_t next = end;
      while (next < text.size() && text[next] == L' ') ++next;
      Token token = Token::Plain;
      if (dashed) token = Token::Function;
      else if (KeywordAt(word)) token = Token::Keyword;
      else if (next < text.size() && text[next] == L'(') token = Token::Function;
      else if (rules.capitalTypes && iswupper(ch) && word.size() > 1) token = Token::Type;
      Take(end, token);
      return;
    }
    Take(at + 1, Token::Plain);
  }
};

} // namespace

std::vector<Span> Highlight(std::wstring_view language, std::wstring_view code) {
  const auto name = Lower(language);
  if (name == L"diff" || name == L"patch" || name == L"udiff") return Diff(code);
  for (const auto& rules : Languages) {
    if (!name.empty() && Contains(rules.names, name)) return Lexer(rules, code).Run();
  }
  if (code.empty()) return {};
  return {{code.size(), Token::Plain}};
}

} // namespace winmr
