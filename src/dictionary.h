/************************************************************************
 *
 *  WinMR - Chinese-English Dictionary
 *
 *  FILE:      dictionary.h
 *
 *  PURPOSE:   Looks words up in CC-CEDICT (cedict_ts.u8), both ways: the
 *             Chinese word that starts at a character, and the Chinese
 *             words for an English word. The reader uses it to translate
 *             the word under the mouse or a selection.
 *
 *             No window dependency, so it is unit tested on its own.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace winmr::dictionary {

// The dictionary file WinMR looks for next to WinMR.exe.
inline constexpr std::wstring_view FileName = L"cedict_ts.u8";
// Word counts (jieba's dict.txt) that rank English lookups when present.
inline constexpr std::wstring_view FrequencyFileName = L"jieba_dict.txt";

// One dictionary entry, ready to show.
struct Word {
  std::wstring headword;              // simplified
  std::wstring pinyin;                // with tone marks: "zhōng guó"
  std::vector<std::wstring> senses;   // as CC-CEDICT gives them
};

struct Translation {
  std::wstring query;                 // the Chinese word found, or the English word as looked up ("eat" for "eating")
  size_t start = 0;                   // the text covered, in UTF-16 units of the text given
  size_t length = 0;
  bool chinese = false;
  std::vector<Word> words;            // best first
  size_t more = 0;                    // matches left out by the limit
};

class Dictionary {
public:
  // Parses the CC-CEDICT text (UTF-8). Throws when it holds no entries.
  explicit Dictionary(std::string text);
  // Also reads FrequencyFileName from the same folder when it is there.
  static std::unique_ptr<Dictionary> Load(const std::filesystem::path& path);

  // Word counts, one "word count [tag]" per line (UTF-8). Without them
  // English lookups guess commonness from how many words use a character.
  // Returns how many dictionary entries got a count.
  size_t AddFrequencies(std::string_view counts);

  size_t Size() const { return entries.size(); }

  // The words `text` starts with, longest first: for 中国人 that is 中国人,
  // 中国 and 中. `length` is that of the longest.
  Translation Chinese(std::wstring_view text, size_t limit = 8) const;

  // The Chinese for an English word or short phrase. When the word itself is
  // not found, plain inflections are tried (books, eating, tried, quickly).
  Translation English(std::wstring_view text, size_t limit = 8) const;

private:
  struct Entry { uint32_t offset; uint32_t length; };
  struct ChineseKey { uint32_t offset; uint16_t length; uint32_t entry; };
  // `verb`: the sense part read "to ...". `phrasal`: a partial key that is
  // the verb of a phrasal verb ("look" from "to look at").
  struct EnglishKey { uint32_t offset; uint16_t length; uint8_t sense; uint8_t words; uint32_t entry; bool verb; bool phrasal; };

  struct Candidate { int score; uint32_t entry; std::string key; bool verb; };

  std::wstring_view ChineseText(const ChineseKey& key) const { return {chinesePool.data() + key.offset, key.length}; }
  std::string_view EnglishText(const EnglishKey& key) const { return {englishPool.data() + key.offset, key.length}; }
  Word Make(uint32_t entry) const;
  int Commonness(std::string_view simplified) const;
  void Score(const std::string& key, int penalty, std::string_view original, std::vector<Candidate>& candidates) const;

  std::string text;                   // the whole file; entries point into it
  std::vector<Entry> entries;
  std::vector<uint32_t> characterUse; // per UTF-16 unit: the simplified headwords using it
  std::vector<uint32_t> frequency;    // per entry, from AddFrequencies; empty without them
  std::wstring chinesePool;
  std::vector<ChineseKey> chinese;    // both forms of every headword, sorted
  size_t longest = 0;                 // longest headword, in UTF-16 units
  std::string englishPool;
  std::vector<EnglishKey> exact;      // whole senses ("eat" from "to eat"), sorted
  std::vector<EnglishKey> partial;    // single words of short senses ("eat" from "to eat a meal"), sorted
};

// A CC-CEDICT pinyin with tone numbers, "zhong1 guo2", with tone marks,
// "zhōng guó". "u:" and "v" become ü.
std::wstring PinyinMarks(std::wstring_view numbered);

// Hanzi (CJK unified and compatibility ideographs, and 〇).
bool IsHan(char32_t c);

// Where a lookup at `position` of `text` starts: a Chinese character starts
// a Chinese lookup there, a letter covers its whole English word. `length`
// is 0 when there is nothing to look up.
struct Target {
  size_t start = 0;
  size_t length = 0;
  bool chinese = false;
};
Target WordAt(std::wstring_view text, size_t position);

// The translation of the word at `position` of `text`; empty `words` when
// there is none. Positions in the result are in `text`.
Translation TranslateAt(const Dictionary& dictionary, std::wstring_view text, size_t position, size_t limit = 8);

// A selection: Chinese text is split into dictionary words, each shown
// once; anything else is looked up as English.
Translation TranslateText(const Dictionary& dictionary, std::wstring_view text, size_t limit = 12);

} // namespace winmr::dictionary
