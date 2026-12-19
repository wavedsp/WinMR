# WinMR

WinMR — Multi-Reader for Windows — is a fast, read-only reader for Markdown,
PDF and EPUB files, written in plain Win32 C++20. It grew out of
[WinMDV](../WinMDV), which stays a simple Markdown viewer; WinMR adds the
features that need more code, starting with PDF bookmarks and EPUB books. It parses Markdown
with MD4C, turns it straight into RTF and shows it in the RichEdit control
that ships with Windows (Msftedit.dll), so it starts quickly, needs no runtime
and stays small. PDF pages are drawn by the PDF support built into Windows
(Windows.Data.Pdf); the bookmarks, which Windows.Data.Pdf cannot read, come
from PDFio and zlib. EPUB books are unpacked with the same zlib and turned
into Markdown, so they read like any Markdown file. Everything is linked statically into the one
executable, so no extra DLL is needed.

## Features

- Chinese ⇄ English translation: Markdown, text and EPUB tabs look words up
  in CC-CEDICT (about 125 000 entries), shipped next to `WinMR.exe` as
  `cedict_ts.u8`. Rest the mouse on an English word for a moment and a
  popup shows its Chinese words (simplified, even for traditional text) with
  pinyin and meanings, most common first;
  inflected forms (`eating`, `books`, `tried`) are looked up as their base
  word, noted as `eating → eat`. Chinese has no spaces, so it is never
  guessed from the mouse alone: select a word or phrase, then rest the mouse
  on the selection. A one-word selection shows all its readings (行 xíng,
  háng), a longer one is split into dictionary words, longest match first,
  each with its main reading. Right-clicking the text offers Translate (the
  selection, or the word under the mouse, Chinese included: the longest
  dictionary word starting there), Copy, Select All and Translate on Hover,
  which turns the hover popup on or off for that document. It is off for a new
  document and remembered per document (`[History]` in settings.ini).
  The popup never takes the focus; it closes when the mouse leaves the word,
  on a click, scroll or key, or with Esc. The dictionary is read on a worker
  thread the first time the mouse moves over the text (about half a second).
  CC-CEDICT has no word frequencies, so English results are ranked by the
  word counts of jieba's dictionary (`jieba_dict.txt`, next to `cedict_ts.u8`)
  together with whole-sense matches and sense order, with no surnames or
  archaic senses first. A word used both ways keeps its second kind in second
  place: `look` shows 看 (to look at), then 模样 (appearance). Without
  `jieba_dict.txt` the ranking falls back to guessing from common characters;
  without `cedict_ts.u8` translation is simply not offered. PDFs and the
  Lister plugin are not translated
- PDF viewing: `.pdf` files (or any file starting with `%PDF-`) open in a tab
  like Markdown files, from the Open dialog, the command line, drag and drop,
  links, a second launch or the saved session. All pages are stacked with a
  thin frame and shadow on the theme background, fitted to the window width
  (never wider than 200 %). The text size control, Ctrl+Plus / Minus,
  Ctrl+wheel and Ctrl+0 zoom from 20 % to 400 % or back to fit width, keeping
  the page in view; the wheel, scroll bars, arrows, Page Up / Down, Space and
  Home / End scroll. The status line shows "Page n of N" and the zoom, and the
  page and zoom are remembered per tab. Pages are rendered on a worker thread,
  only those in view and one either side, at zoom × DPI, with a small page
  cache (12 pages / 200 MB); the window never waits for them. Find, Edit
  externally and Print are Markdown features muted while a PDF is shown
- PDF bookmarks: a PDF's outline is shown in the contents sidebar as a tree,
  first folded to the top level (only the first-level bookmarks show), with
  folding remembered like Markdown headings after that. Right-clicking the
  contents (Markdown or PDF) offers Expand All and Collapse All. Choosing a bookmark goes to
  the top of its page, and the bookmark of the page in the middle of the view
  is highlighted as you scroll. Bookmarks may aim at a page directly, through
  a GoTo action or through a named destination; titles in UTF-16, UTF-8 or
  PDFDocEncoding are shown correctly. A PDF without bookmarks takes the whole
  width and Contents is muted. The outline is read on the page view's worker
  thread with PDFio (up to 10 000 bookmarks, 32 levels; loops are ignored)
  Password-protected PDFs show "This PDF is password protected;
  password-protected PDFs are not supported yet."; damaged ones show why they
  cannot be opened. PDFs up to 512 MB
- Chapter headings for plain text: a `.txt` file without Markdown headings
  gets them from its chapter lines, so a novel has a contents sidebar. Short
  lines such as `第一卷`, `第一章 ...`, `第十回`, `第三节`, `序言`, `后记`,
  `Part One`, `Chapter 3`, `Chapter IV` or `Epilogue` become headings, ranked
  volume, chapter, section, and the first line becomes the title. Lines that
  end like a sentence, numbered list items and a plain list of chapter titles
  (repeated later) are left alone, as is a file with only one chapter line.
  Lines such as `1.“犯强汉者，虽远必诛！”` or `2.豺狼当道` after a blank line
  are chapters too when they are numbered 1, 2, 3 and so on, at least three
  of them; the number must be followed directly by the title, so a Markdown
  list item (`1. text`) is never one.
  Only the shown text changes, never the file.
- Plain text paragraphs: each line of a `.txt` file is a paragraph, as most
  Chinese novels are written, even without blank lines between them. A
  hard-wrapped file (most lines broken near the same width, up to 160
  columns, like Project Gutenberg books) is read as Markdown instead: lines
  join into paragraphs that blank lines separate, and lines that start with
  `　`, a tab or two spaces still begin a new one. Chinese lines join with no
  space between them.
- EPUB books: EPUB 2 and EPUB 3 `.epub` files open in a tab and are shown
  like Markdown, so find, text size, themes, printing and the contents sidebar
  all work. Each chapter of the reading order is converted from XHTML to
  Markdown (headings, paragraphs, emphasis, lists, quotes, code, tables,
  pictures, links; scripts, styles and page-break markers are dropped) and the
  chapters follow one another divided by a rule. The book's own table of
  contents (the EPUB 3 nav, else the EPUB 2 NCX) fills the contents sidebar,
  first folded to the top level; entries need not repeat the chapter's heading.
  When it lists less than the book holds, such as only its volumes, it is
  filled in from the book's own contents pages (pages that are mostly links
  into the book), else from chapter lines styled as paragraphs, nested under
  the entries they fall in; those chapter titles are shown as headings in the
  text too.
  Books made from plain text that lost their line breaks, a whole chapter in
  one paragraph, are split again where each old paragraph's `　　` indent
  (two or more full-width spaces) falls within the text.
  Links within the book move to their place, links to other files and the web
  open as usual, and the book's pictures are shown in the text. A picture
  standing for a rare character (sized in em, or of class `gaiji`) is drawn
  at the size of the text around it. Text in
  UTF-8, UTF-16 or windows-1252 and HTML entities are decoded. Of the
  publisher's CSS only fonts are applied, such as quotes in KaiTi: the
  `font-family` of simple rules (tag, `.class`, `tag.class`) and `style`
  attributes, using installed fonts only (an `@font-face` counts through its
  `local()` names, and Chinese font names map to their installed English
  names). Headings and code keep the reader's fonts, and the body font, sizes
  and colours stay the reader's. Fixed-layout pages are not applied, and Edit
  externally is muted.
  Books with DRM show "This EPUB is protected (DRM) and cannot be shown.";
  font obfuscation alone is not DRM and is read. Books up to 512 MB
- CommonMark plus the GitHub extensions enabled in MD4C: tables, task lists,
  strikethrough and permissive autolinks (URL, www and e-mail)
- Headings, emphasis, inline code, fenced and indented code blocks, nested
  block quotes, bullet, numbered and task lists, horizontal rules, and tables
  with a header row, column alignment and grid lines
- Raw HTML is switched off in the parser, so `<script>` and other markup are
  shown as text and nothing in a document can run
- Local pictures are drawn inline (`.png .jpg .jpeg .jpe .jfif .gif .bmp .dib
  .webp .tif .tiff .ico .heic .heif`, through the Windows Imaging Component;
  GIFs show their first frame). Pictures follow the text size, never grow past
  the reading width, are shrunk above 2000 pixels, and open in their default
  application when clicked. Remote pictures are never downloaded, and remote,
  missing, unreadable or over-32 MB pictures stay `[Image: …]` links
- YAML front matter (a leading `---` … `---` block) is shown as a
  highlighted YAML block instead of a rule and a heading, and stays out of the
  contents sidebar
- Syntax highlighting for fenced code blocks in C, C++, C#, Java, Kotlin,
  JavaScript, TypeScript, JSON, Python, PowerShell, shell, batch, Rust, Go,
  Swift, SQL/KQL, YAML, INI/TOML, XML/HTML, CSS, CMake, Lua, Ruby, PHP and
  diff (common aliases such as `c++`, `ps1`, `sh` or `yml` work too); other
  languages are shown plain
- GitHub emoji shortcodes (`:rocket:`, `:tada:`, `:white_check_mark:` …,
  about 570 names) in text; inline code and code blocks are left alone
- Print (Ctrl+P or the toolbar): always in Ayu Light at normal size,
  whatever the screen shows, with ¾-inch margins and the file name and page
  number in the footer; choose "Microsoft Print to PDF" to save a PDF
- Contents sidebar listing up to 2000 headings as a collapsible tree; clicking
  a heading scrolls to it, the current section follows the reading position,
  and the sidebar can be resized (mouse, or Left / Right / Home / End on the
  divider) or hidden
- Links: `#slug` anchors scroll inside the document (slugs are numbered the
  way GitHub numbers repeated titles), relative `.md`, `.markdown` and `.txt`
  links open in a new tab, `http`, `https` and `mailto` links open in the
  default browser or mail program; anything else (executables, other URL
  schemes) is ignored
- Up to 20 documents in tabs, at most two rows of 10; each tab shows the file
  name with the full path as a tooltip, tabs can be dragged to reorder them,
  and middle-click closes one. Opening more files than fit shows a warning
  that lists the refused files
- Right-click a tab for its menu: Copy File Name, Copy Full Path (to the
  clipboard; the status line confirms), Show in Folder (Explorer with the
  file selected), Reload and Close
- Automatic reload when an open file changes on disk, keeping the reading
  position; a file caught mid-write keeps its last good copy until it can be
  read again
- Encodings: UTF-8 with or without BOM, UTF-16 LE/BE with BOM, Chinese
  GB18030 (GBK, GB2312) on a Windows whose code page is not East Asian when
  the text is mostly common Chinese characters, otherwise the Windows ANSI
  code page (Windows-1252 when the system code page is UTF-8); files over
  64 MB are refused. In GBK text the undefined pair A3 A0, which old Chinese
  text tools wrote to indent paragraphs, is shown as a full-width space
  rather than a box
- Ayu Dark and Ayu Light themes with the MarkText palettes, switched with the
  toolbar button or Ctrl+T
- Find bar (Ctrl+F, F3 / Shift+F3)
- One text size, 50 % to 250 % in 10 % steps, for body text, headings, code,
  tables and the contents sidebar: drag the slider at the right of the status
  bar, click its small or large "A", or use Ctrl+Plus / Minus, Ctrl+wheel or
  the wheel over the slider; click the percentage or press Ctrl+0 for 100 %.
  The reading position is kept when the size changes
- Edit externally (Ctrl+E) opens the file in Notepad (the tabbed Windows 11
  Notepad, otherwise classic Notepad) at the line being read: the caret goes
  there and the line is shown at the same height as in WinMR (moved the way
  Notepad's own Go To does, so its scrolling carries on smoothly from
  there), also in Notepad's formatted Markdown view and
  when the file is already open in another Notepad tab. Without Notepad the
  program set to edit or open .md (then .txt) files is used, with a line
  argument for VS Code, Notepad++ and Sublime Text; if none starts, Windows
  "Open with" is shown, and a failure is reported instead of ignored
- Tabs, toolbar buttons, the find bar and the text size controls light up
  under the mouse; Edit externally, Reload and Print are muted while no file
  is open
- **Help** (F1) opens a scrollable guide to reading, the toolbar, the tab menu,
  the text size and every shortcut key, in the current theme; **About** shows
  the version
- Drag and drop files onto the window
- Single instance: launching `WinMR.exe file.md` while WinMR runs opens the
  file in the existing window (the 20-tab warning applies there too)
- Open tabs, active tab, reading positions, folded contents entries, window
  position and size, sidebar width, contents visibility, theme and text size
  are remembered between runs

## Requirements

- Windows 10 or 11, x64 or ARM64 (PDF viewing uses Windows.Data.Pdf, part of Windows)
- Visual Studio 2022 with the "Desktop development with C++" workload (MSVC
  x64 tools and the bundled CMake), or CMake 3.24 or newer on the `PATH`
- For the ARM64 build, "MSVC v143 - VS 2022 C++ ARM64/ARM64EC build tools (Latest)"
  (`Microsoft.VisualStudio.Component.VC.Tools.ARM64`); without it `build.ps1`
  builds x64 only and prints a warning. `build.ps1` builds ARM64 with the newest
  installed MSVC that has the ARM64 compiler
- Network access on first build: `get-dependencies.ps1` downloads MD4C,
  PDFio and zlib at the versions pinned in `native-dependencies.json` and
  verifies their SHA-256
- The Windows SDK headers for C++/WinRT (installed with the C++ workload)

## Build

```powershell
.\build.ps1          # Release build, writes bin\WinMR.exe, bin\WinMR.wlx64 and bin\WinMR-convert.exe,
                     # plus bin\arm64\WinMR.exe and bin\arm64\WinMR-convert.exe
.\build.ps1 -Test    # also runs the ctest suite (Markdown rendering, PDF and EPUB tests) on the x64 build
.\build.ps1 -NoArm64 # x64 only
.\build.ps1 -OutputDirectory D:\apps\WinMR
```

The version is set in one place, the three numbers in `src\version.h`. The
About dialog, the file properties, CMake's `project(VERSION)` and the
manifest all take it from there.

`build.ps1` first runs `get-dependencies.ps1`, which unpacks MD4C, PDFio and
zlib into the git-ignored `native\md4c`, `native\pdfio` and `native\zlib`
folders, and the CC-CEDICT dictionary (`cedict_ts.u8`) with jieba's word
counts (`jieba_dict.txt`, pinned to a commit) into `native\cedict`; the build
copies both next to each `WinMR.exe`. MDBG republishes CC-CEDICT
daily under the same URL, so when the pinned archive's checksum no longer
matches, the current one is used with a warning, like a vanished pin. The archive is taken, in order, from the
`artifacts\downloads` cache, from the folder named by the `WAVEDSP_DEPS_MIRROR`
environment variable, or from the pinned URL, always checked against the pinned
SHA-256. If a pinned archive has disappeared upstream, the newest MD4C tag
(or PDFio / zlib release) is used instead with a warning, and the choice is recorded in
`artifacts\downloads\resolved-dependencies.json` so later builds reuse it; pin
it in `native-dependencies.json` once it is tested. If nothing can be
downloaded, the build stops with an error saying which file to restore.

`build.ps1` then finds Visual Studio with `vswhere`, configures CMake into `out\`
with the matching generator (for example `Visual Studio 17 2022`) and the newest
installed MSVC that has the compiler for each target, whatever Visual Studio's
default-toolset files say. If Visual Studio or the MSVC version changes, it
reconfigures `out\` and `out-arm64\` from scratch, so no particular compiler
version is needed. It copies `LICENSE.txt`, `THIRD_PARTY_NOTICES.md` and PDFio's
`LICENSE-PDFio.txt` next to the executable. It then configures a second tree,
`out-arm64\`, with `-A ARM64` and builds the ARM64 `WinMR.exe` and
`WinMR-convert.exe` (for Windows on ARM PCs such as the Surface Pro X) into
`bin\arm64`. Total Commander is x64 only, so CMake leaves out the Lister plugin
when the target is ARM64 (option `WINMR_LISTER`), and the ARM64 tests are not
built because they cannot run on an x64 PC.
A direct CMake configure compiles the `native` folders when they exist,
otherwise CMake downloads the pinned archives itself. PDFio and zlib are built
as static libraries without warnings (they are third-party code); PDFio opens
files through `src\pdfioopen.c`, so Unicode paths work.
The same build with CMake directly:

```powershell
cmake -S . -B out -G "Visual Studio 17 2022" -A x64
cmake --build out --config Release
ctest --test-dir out -C Release --output-on-failure
```

`test\ui_test.ps1` drives the built `bin\WinMR.exe` through its UI (themes,
tabs, find, reload, single instance, session restore, tab limit, PDF and EPUB
tabs) with a throw-away profile. The EPUB test books in `test\data` are made
by `python test\data\make_test_epubs.py` (standard library only); `tools\generate-icon.ps1` rebuilds `src\winmr.ico` from
`src\winmr.svg`.

`tools\convert-text.ps1` converts a text file in a legacy encoding to UTF-8.
WinMR recognizes Chinese GBK text itself, but other legacy encodings (Big5,
Shift-JIS, ...) are read in the ANSI code page, which on an English Windows
turns them into nonsense, and other programs may not recognize GBK. The encoding is detected
(byte order mark, valid UTF-8, else GB18030, which includes GBK) or given
with `-Encoding big5`, `shift_jis`, `1252` and so on. WinMR finds the
chapters of a text file by itself; `-Headings` writes them into the file as
Markdown headings (the first line as the title, `第一章 ...`, `序言`,
`Chapter 3`, ...) for other Markdown viewers:

```powershell
.\tools\convert-text.ps1 'C:\Doc\Books\book.txt' -Headings   # writes book.utf8.txt
```

`tools\convert-umd.ps1` converts a text UMD book (an old Chinese mobile
format) to EPUB 3. It keeps the title, author, publisher, date, cover and the
book's chapters. It also turns chapter lines in the text (`第一章 ...`, `前言`,
`Chapter 3`, ...) into headings and contents entries. Comic (picture) UMD
books are not supported. The tool writes the EPUB beside the input unless you
give `-OutFile`. It also writes a Markdown copy, which is easier to edit than
an EPUB, plus the cover picture: `book.md` and `book.cover.gif`. An existing
file is replaced only with `-Force`:

```powershell
.\tools\convert-umd.ps1 'C:\Doc\Books\book.umd'               # writes book.epub, book.md
Get-ChildItem C:\Doc\Books\*.umd | ForEach-Object { .\tools\convert-umd.ps1 $_.FullName }
```

For MOBI and AZW3 books without DRM, use Calibre's `ebook-convert book.azw3 book.epub`
(https://calibre-ebook.com).

`tools\convert-books.ps1` converts every UMD, MOBI and AZW3 (also AZW and
PRC) book in a folder: UMD with `convert-umd.ps1`, the Kindle formats with
Calibre, found on `PATH`, in its usual install folder, or given with
`-Calibre`. Each book gets an EPUB beside it. A book that already has one is
skipped, so the script can be run again after you add books. `-Force`
converts again and replaces those files, including edits made to a UMD
book's Markdown copy. `-WhatIf` lists what would be done:

```powershell
.\tools\convert-books.ps1 C:\Doc\Books -Recurse
```

`bin\WinMR-convert.exe`, built with WinMR, converts every `.txt` and `.epub`
book in a folder (or the files given) to a Markdown file beside it, for
WinMR or any other Markdown viewer. Text is decoded as WinMR reads it
(UTF-8, UTF-16, GBK/GB18030), and its chapters are found from the whole book.
Besides the chapter lines WinMR knows (`第一章 ...`, `序言`, `1.标题`), it finds:

- the titles of a contents list where they come again in the text, with
  `(2)` or `（下）` as a part of that chapter;
- series of short lines that number the same words 1, 2, 3 through the book
  (`煮酒论英雄之一`, `1壮丽的废墟`, `半明半灭大明朝(2)`);
- in a book with none of those, titles with a subtitle after a dash
  (`梦幻帝京――汴梁的生活`, or only `――岳飞之死`).

Hard wrapped lines are joined into paragraphs. An EPUB book is converted as WinMR
shows it: its pictures go to a `<name>.images` folder, links within the book
lead to anchors, the table of contents becomes headings, and such chapter
lines in its text are added under them. Some books have chapters that none of
these find; they keep plain paragraphs there. A book that already has a `.md`
is skipped unless `-f` is given; `-r` also converts the folders below:

```powershell
.\bin\WinMR-convert.exe C:\Doc\Books        # writes C:\Doc\Books\<name>.md
.\bin\WinMR-convert.exe -f -r C:\Doc\Books  # converts again, folders below too
```

## Command line

```text
WinMR.exe [options] [file ...]
  --profile <dir>   keep settings.ini in <dir> instead of the default
  --smoke-test      load the files, report and exit; settings are not changed
  --report <file>   write the smoke-test report to <file>
```

## Keyboard shortcuts

| Keys | Action |
| --- | --- |
| Ctrl+O | Open files |
| Ctrl+W | Close tab |
| Ctrl+Tab / Ctrl+Shift+Tab | Next / previous tab |
| Ctrl+1 … Ctrl+9 | Go to tab 1 … 9 |
| Ctrl+F, F3, Shift+F3 | Find, find next, find previous |
| Ctrl+B | Show or hide the contents |
| Ctrl+E | Edit externally |
| Ctrl+P | Print (Microsoft Print to PDF makes a PDF) |
| Ctrl+R, F5 | Reload |
| Ctrl+T | Switch between Ayu Dark and Ayu Light |
| Ctrl+Plus / Ctrl+Minus / Ctrl+0 | Larger / smaller / normal text size (PDF: zoom in / out / fit width) |
| Ctrl+wheel | Larger / smaller text size (PDF: zoom) |
| F6 | Move focus between contents and document |
| F1 | Help Topics |
| Esc | Close the translation popup or the find bar |

## Settings

Settings live in `%USERPROFILE%\.winmr\settings.ini` (or the `--profile`
folder). The file is created when it is missing and rewritten whenever tabs,
the theme, the text size (`TextScale`, in percent), the window or the sidebar
change. `[WinMR]` holds those and the open tabs (`File<n>`, `Active`).

`[History]` remembers each document, open or closed, so a file opened again
comes back where you left it. `File<n>` is its path and `Scroll<n>` its
reading position. A PDF also stores its page (`Page<n>`, `PageOffset<n>` in
thousandths of the page) and zoom (`Zoom<n>`, 0 for fit width).
`Folded<n>` = 1 once a PDF's bookmarks (or an EPUB's contents) have been
folded to the top level, so your own folding is kept, and `Collapsed<n>`
lists the folded sidebar entries. `Hover<n>` = 1 turns on the translation
popup on hover for that document (Translate on Hover in the text's
right-click menu); it is off for a document opened for the first time.
Documents are listed most recently used first: opening a file, switching to
its tab or closing it moves it to the top. Up to 200 are kept; past that the
least recently used is forgotten, but never one open in a tab.

## Supported files

The Open dialog lists all supported files, Markdown files (`*.md`,
`*.markdown`, `*.mdown`, `*.txt`), PDF documents (`*.pdf`), EPUB books
(`*.epub`) and All files.
Files ending in `.pdf` (any case) or with a `%PDF-<digit>` header at the start
of a line in the first 1024 bytes are shown as PDF, and files ending in
`.epub` as books; dropped files and
command-line arguments are otherwise opened whatever their extension and read
as Markdown text. Relative links inside a document open in a new tab only when
they end in `.md`, `.markdown`, `.txt`, `.pdf` or `.epub`.

## Limits

- 20 open documents (two rows of 10 tabs)
- 2000 entries in the contents sidebar
- 64 MB per Markdown file, 512 MB per PDF or EPUB (64 MB per file inside a
  book and 64 MB of text for the whole book)
- 32 MB per picture file; pictures above 2000 pixels are shrunk

## Total Commander Lister plugin

Every x64 build also writes `WinMR.wlx64`, a 64-bit Lister plugin for Total
Commander made from the same reader code, and `WinMR_wlx.zip`, the plugin
packed with `pluginst.inf`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md` and
`LICENSE-PDFio.txt` for automatic installation. It shows Markdown, plain
text, EPUB and PDF files, one document per Lister window: there are no tabs,
find bar, printing or external editing. It does show the same rendering,
pictures, fonts, themes and contents sidebar. Text files get the same chapter
headings and paragraphs as in WinMR, EPUB books list their table of contents,
and PDFs list their bookmarks.

To install it, open `WinMR_wlx.zip` in Total Commander (Enter or Ctrl+PgDn)
and accept the install prompt, or open Configuration > Options > Plugins >
Lister plugins (WLX), choose Add and pick `WinMR.wlx64`. Press F3 on a
`.md`, `.markdown`, `.mdown`, `.mkd`, `.mkdn`, `.mdwn`, `.txt`, `.epub` or
`.pdf` file; in Lister, key 1 still shows a `.txt` file as plain text. Other
files are shown only with Lister's "Show as" choice for plugins. Replace a
loaded plugin only while Total Commander is closed; an older version must be
replaced to get text, EPUB and PDF support.

| Keys | Action |
| --- | --- |
| Ctrl+B | Show or hide the contents |
| Ctrl+T | Switch between Ayu Dark and Ayu Light |
| Ctrl+Plus / Ctrl+Minus / Ctrl+0, Ctrl+wheel | Text size, or PDF zoom (Ctrl+0 fits the width) |
| F6 | Move focus between contents and document |
| Alt+Left, mouse back button | Back, after following a link or bookmark |
| F7, F3 (Lister) | Find, find next (not for PDF) |

The right-click menu has Copy, Select all, Back and the same settings; for a
PDF it has Zoom in, Zoom out and Fit width instead of Copy and Select all.
PDF pages are pictures, so PDF text can't be searched or copied. All other
keys, such as Esc, N, P and the Lister menu keys, go to Lister. Clicking a
link to another Markdown, EPUB or PDF file opens it in the same window, and
links inside a book jump to their target. Web and mail links open in the
browser, and pictures open in the default viewer. The document reloads when
the file changes on disk; a PDF keeps its page and zoom.

The plugin keeps `TextScale`, `SidebarWidth`, `TocVisible` and `Theme`
(`auto`, `dark` or `light`) in the `[WinMR]` section of Total Commander's
`lsplugin.ini`. With `auto`, the theme follows Total Commander's dark mode.
PDF zoom is kept only while the Lister window is open.

## License

MIT, see [LICENSE](LICENSE). Third-party components and credits (MD4C,
PDFio under the Apache License 2.0, zlib, used for PDF bookmarks and EPUB books) are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).