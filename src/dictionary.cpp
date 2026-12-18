/************************************************************************
 *
 *  WinMR - Chinese-English Dictionary
 *
 *  FILE:      dictionary.cpp
 *
 *  PURPOSE:   CC-CEDICT lookups for the reader. The file is kept in memory
 *             as read; the indexes hold offsets into it, so the 125,000
 *             entries cost a few sorted arrays rather than a string each.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "dictionary.h"

#include <windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace winmr::dictionary {
namespace {

// How far behind the best match the best one of the other kind (verb or
// not) may score and still be moved up to second place.
constexpr int OtherKindMargin = 30;

struct Fields {
  std::string_view traditional;
  std::string_view simplified;
  std::string_view pinyin;
  std::string_view definitions;   // "/sense/sense/" without the outer slashes
};

// "TRAD SIMP [pin1 yin1] /sense/sense/"
bool Split(std::string_view line, Fields& fields) {
  const auto first = line.find(' ');
  if (first == std::string_view::npos || first == 0) return false;
  const auto second = line.find(' ', first + 1);
  if (second == std::string_view::npos) return false;
  const auto open = line.find('[', second);
  const auto close = open == std::string_view::npos ? open : line.find(']', open);
  const auto slash = close == std::string_view::npos ? close : line.find('/', close);
  if (slash == std::string_view::npos) return false;
  fields.traditional = line.substr(0, first);
  fields.simplified = line.substr(first + 1, second - first - 1);
  fields.pinyin = line.substr(open + 1, close - open - 1);
  auto definitions = line.substr(slash + 1);
  while (!definitions.empty() && (definitions.back() == '/' || definitions.back() == '\r' || definitions.back() == ' '))
    definitions.remove_suffix(1);
  fields.definitions = definitions;
  return !fields.simplified.empty();
}

template <typename Callback>
void ForEachSense(std::string_view definitions, Callback callback) {
  size_t index = 0;
  while (!definitions.empty()) {
    const auto end = definitions.find('/');
    const auto sense = definitions.substr(0, end);
    if (!sense.empty()) callback(index++, sense);
    if (end == std::string_view::npos) break;
    definitions.remove_prefix(end + 1);
  }
}

std::wstring Widen(std::string_view text) {
  if (text.empty()) return {};
  std::wstring wide(text.size(), L'\0');
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
    wide.data(), static_cast<int>(wide.size()));
  wide.resize(static_cast<size_t>(std::max(count, 0)));
  return wide;
}

// Appends `text` to `pool` as UTF-16 and returns its length there.
size_t AppendWide(std::wstring& pool, std::string_view text) {
  const size_t offset = pool.size();
  pool.resize(offset + text.size());
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
    pool.data() + offset, static_cast<int>(text.size()));
  pool.resize(offset + static_cast<size_t>(std::max(count, 0)));
  return pool.size() - offset;
}

char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool StartsWith(std::string_view text, std::string_view prefix) { return text.substr(0, prefix.size()) == prefix; }

std::string LowerAscii(std::string_view text) {
  std::string lowered(text);
  std::transform(lowered.begin(), lowered.end(), lowered.begin(), Lower);
  return lowered;
}

// Senses that only point elsewhere ("variant of 喫|吃[chi1]") are never the
// translation of an English word.
bool Referral(std::string_view lowered) {
  static constexpr std::array<std::string_view, 15> Prefixes{"variant of", "old variant of", "see ", "used in",
    "surname", "abbr", "cl:", "also written", "also pr", "erhua variant", "japanese variant", "taiwan pr",
    "same as", "also ", "classifier for"};
  return std::any_of(Prefixes.begin(), Prefixes.end(), [&](std::string_view prefix) { return StartsWith(lowered, prefix); });
}

bool Stopword(std::string_view word) {
  static constexpr std::array<std::string_view, 34> Words{"a", "an", "the", "to", "of", "and", "or", "in", "on",
    "for", "with", "by", "at", "from", "as", "be", "is", "are", "into", "out", "up", "one", "it", "its", "his",
    "her", "their", "not", "no", "that", "this", "which", "etc", "s"};
  return std::find(Words.begin(), Words.end(), word) != Words.end();
}

// The second word of a phrasal verb: "look at", "give up", "take off".
bool Particle(const std::string& word) {
  static constexpr std::array<std::string_view, 18> Words{"at", "for", "up", "after", "into", "over", "out", "on",
    "around", "back", "down", "off", "in", "about", "through", "away", "forward", "like"};
  return std::find(Words.begin(), Words.end(), word) != Words.end();
}

// A sense part as an English lookup key: lower case, parenthesized notes
// and [pinyin] dropped, a leading "to" or article dropped, as are sb and
// sth. "(of a person) to eat sth" gives "eat". Empty when it is no key.
std::string Normalize(std::string_view part, std::vector<std::string>& words, bool& verb) {
  words.clear();
  verb = false;
  std::string plain;
  int depth = 0;
  for (const char c : part) {
    if (c == '(' || c == '[') ++depth;
    else if (c == ')' || c == ']') depth = std::max(0, depth - 1);
    else if (!depth) plain += Lower(c);
  }
  if (plain.find('|') != std::string::npos) return {};
  size_t begin = plain.find_first_not_of(' ');
  if (begin == std::string::npos) return {};
  if (Referral(std::string_view(plain).substr(begin))) return {};
  std::string word;
  const auto flush = [&] {
    const auto first = word.find_first_not_of(".,!?\"':;");
    const auto last = word.find_last_not_of(".,!?\"':;");
    if (first != std::string::npos) words.push_back(word.substr(first, last - first + 1));
    word.clear();
  };
  for (const char c : std::string_view(plain).substr(begin)) {
    if (c == ' ') flush();
    else word += c;
  }
  flush();
  verb = words.size() > 1 && words.front() == "to";
  while (words.size() > 1 && (words.front() == "to" || words.front() == "a" || words.front() == "an" || words.front() == "the"))
    words.erase(words.begin());
  if (words.size() > 1) {
    std::erase_if(words, [](const std::string& w) {
      return w == "sb" || w == "sth" || w == "sb's" || w == "sth's" || w == "one's" || w == "oneself" || w == "etc";
    });
  }
  if (words.empty()) return {};
  std::string key;
  for (const auto& w : words) {
    if (!key.empty()) key += ' ';
    key += w;
  }
  return key;
}

// Plain English inflections back to the word: books, boxes, tries, eating,
// stopped, quickly, larger.
std::vector<std::string> Stems(const std::string& word) {
  std::vector<std::string> stems;
  const auto add = [&](std::string stem) {
    if (stem.size() >= 2 && stem != word && std::find(stems.begin(), stems.end(), stem) == stems.end())
      stems.push_back(std::move(stem));
  };
  const auto ends = [&](std::string_view suffix) {
    return word.size() > suffix.size() + 1 && word.compare(word.size() - suffix.size(), suffix.size(), suffix) == 0;
  };
  const auto cut = [&](size_t count) { return word.substr(0, word.size() - count); };
  const auto undouble = [](std::string stem) {
    const size_t n = stem.size();
    if (n >= 3 && stem[n - 1] == stem[n - 2] && std::string_view("aeiouy").find(stem[n - 1]) == std::string_view::npos)
      stem.pop_back();
    return stem;
  };
  if (ends("ies")) add(cut(3) + "y");
  if (ends("ves")) { add(cut(3) + "f"); add(cut(3) + "fe"); }
  if (ends("es")) add(cut(2));
  if (ends("s") && !ends("ss")) add(cut(1));
  if (ends("ied")) add(cut(3) + "y");
  if (ends("ed")) { add(undouble(cut(2))); add(cut(1)); add(cut(2)); }
  if (ends("ing")) { add(undouble(cut(3))); add(cut(3) + "e"); add(cut(3)); }
  if (ends("ily")) add(cut(3) + "y");
  if (ends("ly")) add(cut(2));
  if (ends("est")) { add(undouble(cut(3))); add(cut(2)); }
  if (ends("er")) { add(undouble(cut(2))); add(cut(1)); }
  return stems;
}

bool IsHighSurrogate(wchar_t c) { return c >= 0xD800 && c <= 0xDBFF; }
bool IsLowSurrogate(wchar_t c) { return c >= 0xDC00 && c <= 0xDFFF; }

char32_t CodePoint(std::wstring_view text, size_t at) {
  const wchar_t c = text[at];
  if (IsHighSurrogate(c) && at + 1 < text.size() && IsLowSurrogate(text[at + 1]))
    return 0x10000 + ((static_cast<char32_t>(c) - 0xD800) << 10) + (static_cast<char32_t>(text[at + 1]) - 0xDC00);
  return c;
}

bool IsLetter(wchar_t c) {
  if (c < 0x80) return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
  return c >= 0xC0 && c < 0x250 && c != 0xD7 && c != 0xF7;
}

bool IsJoiner(wchar_t c) { return c == L'\'' || c == L'\x2019' || c == L'-'; }

bool IsSpace(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\x3000' || c == L'\xa0'; }

std::wstring_view Trim(std::wstring_view text, size_t& offset) {
  offset = 0;
  while (offset < text.size() && IsSpace(text[offset])) ++offset;
  size_t end = text.size();
  while (end > offset && IsSpace(text[end - 1])) --end;
  return text.substr(offset, end - offset);
}

wchar_t Marked(wchar_t vowel, int tone) {
  static constexpr std::wstring_view Vowels = L"aeiou\xfc" L"AEIOU\xdc";
  static constexpr std::array<std::wstring_view, 12> Marks{
    L"\x101\xe1\x1ce\xe0", L"\x113\xe9\x11b\xe8", L"\x12b\xed\x1d0\xec", L"\x14d\xf3\x1d2\xf2",
    L"\x16b\xfa\x1d4\xf9", L"\x1d6\x1d8\x1da\x1dc", L"\x100\xc1\x1cd\xc0", L"\x112\xc9\x11a\xc8",
    L"\x12a\xcd\x1cf\xcc", L"\x14c\xd3\x1d1\xd2", L"\x16a\xda\x1d3\xd9", L"\x1d5\x1d7\x1d9\x1db"};
  const auto index = Vowels.find(vowel);
  return index == std::wstring_view::npos ? vowel : Marks[index][static_cast<size_t>(tone - 1)];
}

std::wstring Syllable(std::wstring_view token) {
  if (token.size() < 2 || token.back() < L'1' || token.back() > L'5' || !IsLetter(token.front())) return std::wstring(token);
  const int tone = token.back() - L'0';
  std::wstring syllable;
  for (size_t i = 0; i + 1 < token.size(); ++i) {
    const wchar_t c = token[i];
    if ((c == L'u' || c == L'U') && i + 2 < token.size() && token[i + 1] == L':') {
      syllable += c == L'u' ? L'\xfc' : L'\xdc';
      ++i;
    } else if (c == L'v') syllable += L'\xfc';
    else if (c == L'V') syllable += L'\xdc';
    else syllable += c;
  }
  if (tone == 5) return syllable;
  // a or e takes the mark, then the o of ou, else the last vowel.
  size_t at = syllable.find_first_of(L"aeAE");
  if (at == std::wstring::npos) {
    const auto ou = syllable.find_first_of(L"oO");
    if (ou != std::wstring::npos && ou + 1 < syllable.size() && (syllable[ou + 1] == L'u' || syllable[ou + 1] == L'U')) at = ou;
  }
  if (at == std::wstring::npos) at = syllable.find_last_of(L"aeiou\xfc" L"AEIOU\xdc");
  if (at != std::wstring::npos) syllable[at] = Marked(syllable[at], tone);
  return syllable;
}

// A sense refers to words as "traditional|simplified[pinyin]" ("variant of
// 喫|吃[chi1]"); only the simplified form is shown.
std::wstring SimplifiedOnly(std::wstring sense) {
  const auto han = [&](size_t at) {
    return IsHan(sense[at]) || IsHighSurrogate(sense[at]) || IsLowSurrogate(sense[at]);
  };
  for (auto bar = sense.find(L'|'); bar != std::wstring::npos; bar = sense.find(L'|', bar)) {
    size_t start = bar;
    while (start > 0 && han(start - 1)) --start;
    if (start < bar && bar + 1 < sense.size() && han(bar + 1)) {
      sense.erase(start, bar + 1 - start);
      bar = start;
    } else ++bar;
  }
  return sense;
}

} // namespace

bool IsHan(char32_t c) {
  return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) || (c >= 0xF900 && c <= 0xFAFF) ||
    (c >= 0x20000 && c <= 0x323AF) || c == 0x3007;
}

std::wstring PinyinMarks(std::wstring_view numbered) {
  std::wstring result;
  size_t i = 0;
  while (i < numbered.size()) {
    if (numbered[i] == L' ') { result += L' '; ++i; continue; }
    const auto end = std::min(numbered.find(L' ', i), numbered.size());
    result += Syllable(numbered.substr(i, end - i));
    i = end;
  }
  return result;
}

Dictionary::Dictionary(std::string content) : text(std::move(content)), characterUse(0x10000) {
  if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
  std::vector<std::string> words;
  bool verb = false;
  size_t position = 0;
  while (position < text.size()) {
    auto end = text.find('\n', position);
    if (end == std::string::npos) end = text.size();
    const std::string_view line(text.data() + position, end - position);
    Fields fields;
    if (!line.empty() && line.front() != '#' && Split(line, fields) && text.size() < UINT32_MAX) {
      const auto entry = static_cast<uint32_t>(entries.size());
      entries.push_back({static_cast<uint32_t>(position), static_cast<uint32_t>(line.size())});
      const auto addChinese = [&](std::string_view form) {
        const auto offset = chinesePool.size();
        const auto length = AppendWide(chinesePool, form);
        if (!length || length > UINT16_MAX) { chinesePool.resize(offset); return; }
        chinese.push_back({static_cast<uint32_t>(offset), static_cast<uint16_t>(length), entry});
        longest = std::max(longest, length);
      };
      addChinese(fields.traditional);
      if (fields.simplified != fields.traditional) addChinese(fields.simplified);
      {
        const auto simplified = Widen(fields.simplified);
        for (size_t i = 0; i < simplified.size(); ++i) {
          if (simplified.find(simplified[i]) == i) ++characterUse[simplified[i]];
        }
      }
      ForEachSense(fields.definitions, [&](size_t index, std::string_view sense) {
        if (index > UINT8_MAX) return;
        // One sense can list several translations: "to eat; to consume".
        while (!sense.empty()) {
          const auto stop = sense.find(';');
          const auto key = Normalize(sense.substr(0, stop), words, verb);
          if (!key.empty() && words.size() <= 4 && key.size() <= UINT16_MAX) {
            const auto offset = static_cast<uint32_t>(englishPool.size());
            englishPool += key;
            exact.push_back({offset, static_cast<uint16_t>(key.size()), static_cast<uint8_t>(index),
              static_cast<uint8_t>(words.size()), entry, verb, false});
            if (words.size() > 1) {
              const bool phrasal = verb && std::all_of(words.begin() + 1, words.end(), Particle);
              for (const auto& word : words) {
                if (Stopword(word) || word.size() < 2) continue;
                const auto wordOffset = static_cast<uint32_t>(englishPool.size());
                englishPool += word;
                partial.push_back({wordOffset, static_cast<uint16_t>(word.size()), static_cast<uint8_t>(index),
                  static_cast<uint8_t>(words.size()), entry, verb, phrasal && &word == &words.front()});
              }
            }
          }
          if (stop == std::string_view::npos) break;
          sense.remove_prefix(stop + 1);
        }
      });
    }
    position = end + 1;
  }
  if (entries.empty()) throw std::runtime_error("The dictionary has no CC-CEDICT entries.");
  std::sort(chinese.begin(), chinese.end(), [&](const ChineseKey& a, const ChineseKey& b) {
    const auto left = ChineseText(a), right = ChineseText(b);
    return left != right ? left < right : a.entry < b.entry;
  });
  const auto byText = [&](const EnglishKey& a, const EnglishKey& b) {
    const auto left = EnglishText(a), right = EnglishText(b);
    return left != right ? left < right : a.entry < b.entry;
  };
  std::sort(exact.begin(), exact.end(), byText);
  std::sort(partial.begin(), partial.end(), byText);
}

std::unique_ptr<Dictionary> Dictionary::Load(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("Cannot open the dictionary " + path.filename().string() + ".");
  std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  auto dictionary = std::make_unique<Dictionary>(std::move(content));
  // The counts only rank results; the dictionary works without them.
  std::ifstream counts(path.parent_path() / FrequencyFileName, std::ios::binary);
  if (counts) dictionary->AddFrequencies(std::string((std::istreambuf_iterator<char>(counts)), std::istreambuf_iterator<char>()));
  return dictionary;
}

size_t Dictionary::AddFrequencies(std::string_view counts) {
  frequency.assign(entries.size(), 0);
  size_t matched = 0;
  if (counts.starts_with("\xEF\xBB\xBF")) counts.remove_prefix(3);
  while (!counts.empty()) {
    auto end = counts.find('\n');
    const auto line = counts.substr(0, end);
    counts.remove_prefix(end == std::string_view::npos ? counts.size() : end + 1);
    const auto space = line.find(' ');
    if (space == std::string_view::npos || !space) continue;
    uint32_t count = 0;
    for (size_t i = space + 1; i < line.size() && line[i] >= '0' && line[i] <= '9'; ++i)
      count = count > (UINT32_MAX - 9) / 10 ? UINT32_MAX : count * 10 + static_cast<uint32_t>(line[i] - '0');
    if (!count) continue;
    const auto word = Widen(line.substr(0, space));
    const auto first = std::lower_bound(chinese.begin(), chinese.end(), std::wstring_view(word),
      [&](const ChineseKey& key, std::wstring_view value) { return ChineseText(key) < value; });
    for (auto key = first; key != chinese.end() && ChineseText(*key) == word; ++key) {
      if (!frequency[key->entry]) ++matched;
      frequency[key->entry] = std::max(frequency[key->entry], count);
    }
  }
  if (!matched) frequency.clear();
  return matched;
}

Word Dictionary::Make(uint32_t entry) const {
  Fields fields;
  Split(std::string_view(text).substr(entries[entry].offset, entries[entry].length), fields);
  Word word;
  word.headword = Widen(fields.simplified);
  word.pinyin = PinyinMarks(Widen(fields.pinyin));
  ForEachSense(fields.definitions, [&](size_t, std::string_view sense) { word.senses.push_back(SimplifiedOnly(Widen(sense))); });
  return word;
}

Translation Dictionary::Chinese(std::wstring_view query, size_t limit) const {
  Translation result;
  result.chinese = true;
  std::vector<uint32_t> shown;
  for (size_t length = std::min(longest, query.size()); length > 0; --length) {
    if (IsHighSurrogate(query[length - 1])) continue;
    const auto prefix = query.substr(0, length);
    const auto first = std::lower_bound(chinese.begin(), chinese.end(), prefix,
      [&](const ChineseKey& key, std::wstring_view value) { return ChineseText(key) < value; });
    const auto last = std::upper_bound(first, chinese.end(), prefix,
      [&](std::wstring_view value, const ChineseKey& key) { return value < ChineseText(key); });
    if (first == last) continue;
    if (result.query.empty()) {
      result.query = std::wstring(prefix);
      result.length = length;
    }
    // Common words before names: a capital pinyin marks a proper noun.
    std::vector<std::pair<bool, uint32_t>> found;
    for (auto key = first; key != last; ++key) {
      if (std::find(shown.begin(), shown.end(), key->entry) != shown.end()) continue;
      Fields fields;
      Split(std::string_view(text).substr(entries[key->entry].offset, entries[key->entry].length), fields);
      found.emplace_back(!fields.pinyin.empty() && fields.pinyin.front() >= 'A' && fields.pinyin.front() <= 'Z', key->entry);
      shown.push_back(key->entry);
    }
    std::sort(found.begin(), found.end());
    size_t taken = 0;
    for (const auto& item : found) {
      // A few readings of each length, so the shorter words still show.
      if (result.words.size() < limit && taken < 4) {
        result.words.push_back(Make(item.second));
        ++taken;
      } else ++result.more;
    }
  }
  return result;
}

int Dictionary::Commonness(std::string_view simplified) const {
  // CC-CEDICT has no word frequencies. Characters that many words are built
  // from are the everyday ones (吃, 书, 爱), so a word scores by its rarest.
  const auto wide = Widen(simplified);
  uint32_t rarest = UINT32_MAX;
  for (const wchar_t c : wide) rarest = std::min<uint32_t>(rarest, characterUse[c]);
  return rarest == UINT32_MAX ? 0 : static_cast<int>(std::bit_width(rarest));
}

void Dictionary::Score(const std::string& key, int penalty, std::string_view original, std::vector<Candidate>& candidates) const {
  const auto collect = [&](const std::vector<EnglishKey>& index, bool whole) {
    const auto first = std::lower_bound(index.begin(), index.end(), std::string_view(key),
      [&](const EnglishKey& item, std::string_view value) { return EnglishText(item) < value; });
    for (auto item = first; item != index.end() && EnglishText(*item) == key; ++item) {
      Fields fields;
      Split(std::string_view(text).substr(entries[item->entry].offset, entries[item->entry].length), fields);
      std::string_view matched, opening;
      size_t senses = 0;
      ForEachSense(fields.definitions, [&](size_t index, std::string_view sense) {
        if (index == 0) opening = sense;
        if (index == item->sense) matched = sense;
        ++senses;
      });
      const auto sense = LowerAscii(matched);
      // Lower is better: a whole sense, early in its entry, of a common
      // word with many senses wins.
      int score = penalty + (whole ? 0 : item->phrasal ? 8 : 50 + item->words * 6);
      score += std::min(static_cast<int>(item->sense), 10) * 3;
      // "China" is 中国, "china" is 瓷.
      const bool sameCase = !original.empty() && original.front() >= 'A' && original.front() <= 'Z' &&
        matched.find(original) != std::string_view::npos;
      if (sameCase) score -= 8;
      else if (!fields.pinyin.empty() && fields.pinyin.front() >= 'A' && fields.pinyin.front() <= 'Z') score += 40;
      if (Referral(LowerAscii(opening))) score += 25;
      for (const auto* note : {"(literary", "(archaic", "(classical", "(dialect", "(old", "(cantonese", "(taiwan",
        "(tw)", "slang)", "(slang", "(onom.)", "(euph.)", "(dial.)", "(formal)", "(coll.)", "jocular"}) {
        if (sense.find(note) != std::string::npos) { score += 20; break; }
      }
      // "the cat (as in ...)" is an idiom, not the animal.
      if (sense.find("(as in") != std::string::npos) score += 12;
      if (sense.find("(bound form)") != std::string::npos) score += 8;
      const auto characters = Widen(fields.simplified).size();
      score += characters <= 2 ? 0 : characters == 3 ? 4 : 8 + static_cast<int>(characters);
      score -= static_cast<int>(std::min<size_t>(senses, 5));
      if (item->sense == 0) score -= 6;
      // A word's count when known (看 66641, 样子 5676), else a guess from its
      // characters. The count is mostly that of its first senses: 那 "that"
      // is common, its archaic "beautiful" is not.
      const auto count = frequency.empty() ? 0u : frequency[item->entry];
      // The same goes for an archaic or variant reading of a common word.
      const auto entryOpening = LowerAscii(opening);
      const bool rare = Referral(entryOpening) || entryOpening.find("(archaic") != std::string::npos ||
        entryOpening.find("(literary") != std::string::npos || entryOpening.find("(classical") != std::string::npos;
      if (count) score -= 3 * static_cast<int>(std::bit_width(count)) / (item->sense <= 1 && !rare ? 1 : 2);
      else score -= (frequency.empty() ? 2 : 1) * Commonness(fields.simplified);   // missing from the counts: likely rare
      const auto known = std::find_if(candidates.begin(), candidates.end(),
        [&](const Candidate& candidate) { return candidate.entry == item->entry; });
      if (known == candidates.end()) candidates.push_back({score, item->entry, key, item->verb});
      else if (score < known->score) *known = {score, item->entry, key, item->verb};
    }
  };
  collect(exact, true);
  collect(partial, false);
}

Translation Dictionary::English(std::wstring_view query, size_t limit) const {
  std::string original;
  bool space = false;
  for (const wchar_t c : query) {
    if (IsSpace(c)) { space = !original.empty(); continue; }
    if (space) original += ' ';
    space = false;
    if (c == L'\x2019') original += '\'';
    else if (c < 0x80) original += static_cast<char>(c);
    else {
      const wchar_t one[2]{c, 0};
      char bytes[8]{};
      const int count = WideCharToMultiByte(CP_UTF8, 0, one, 1, bytes, sizeof(bytes), nullptr, nullptr);
      original.append(bytes, static_cast<size_t>(std::max(count, 0)));
    }
  }
  if (original.ends_with("'s")) original.resize(original.size() - 2);
  const auto key = LowerAscii(original);
  std::vector<Candidate> candidates;
  if (!key.empty()) Score(key, 0, original, candidates);
  // An inflected word is mostly its stem: "eating" is 吃 before 开吃 "to start eating".
  if (key.find(' ') == std::string::npos) {
    for (const auto& stem : Stems(key)) Score(stem, 12, {}, candidates);
  }
  std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    return a.score != b.score ? a.score < b.score : a.entry < b.entry;
  });
  // "look" is both 看 and 样子: the best of the other kind goes second
  // when it is not far behind.
  if (candidates.size() > 2) {
    const auto other = std::find_if(candidates.begin() + 1, candidates.end(),
      [&](const Candidate& candidate) { return candidate.verb != candidates.front().verb; });
    if (other != candidates.end() && other - candidates.begin() > 1 && other->score - candidates.front().score <= OtherKindMargin)
      std::rotate(candidates.begin() + 1, other, other + 1);
  }
  Translation result;
  result.query = candidates.empty() ? std::wstring(query) : Widen(candidates.front().key);
  result.length = candidates.empty() ? 0 : query.size();
  for (const auto& candidate : candidates) {
    if (result.words.size() < limit) result.words.push_back(Make(candidate.entry));
    else ++result.more;
  }
  return result;
}
Target WordAt(std::wstring_view text, size_t position) {
  if (position >= text.size()) return {};
  if (IsLowSurrogate(text[position]) && position > 0 && IsHighSurrogate(text[position - 1])) --position;
  if (IsHan(CodePoint(text, position))) return {position, std::min<size_t>(text.size() - position, 40), true};
  if (!IsLetter(text[position])) return {};
  size_t start = position;
  while (start > 0 && (IsLetter(text[start - 1]) || (IsJoiner(text[start - 1]) && start > 1 && IsLetter(text[start - 2]))))
    --start;
  size_t end = position + 1;
  while (end < text.size() && (IsLetter(text[end]) || (IsJoiner(text[end]) && end + 1 < text.size() && IsLetter(text[end + 1]))))
    ++end;
  return {start, end - start, false};
}

Translation TranslateAt(const Dictionary& dictionary, std::wstring_view text, size_t position, size_t limit) {
  const auto target = WordAt(text, position);
  if (!target.length) return {};
  if (target.chinese) {
    auto result = dictionary.Chinese(text.substr(target.start, target.length), limit);
    result.start = target.start;
    return result;
  }
  const auto word = text.substr(target.start, target.length);
  auto result = dictionary.English(word, limit);
  result.start = target.start;
  result.length = target.length;
  // "well-known" may not be listed; the part under the mouse may be.
  if (result.words.empty() && word.find(L'-') != std::wstring_view::npos) {
    size_t begin = position;
    while (begin > target.start && text[begin - 1] != L'-') --begin;
    size_t end = position;
    while (end < target.start + target.length && text[end] != L'-') ++end;
    if (end > begin) {
      auto part = dictionary.English(text.substr(begin, end - begin), limit);
      if (!part.words.empty()) {
        part.start = begin;
        part.length = end - begin;
        return part;
      }
    }
  }
  return result;
}

Translation TranslateText(const Dictionary& dictionary, std::wstring_view text, size_t limit) {
  size_t offset = 0;
  const auto trimmed = Trim(text, offset);
  if (trimmed.empty()) return {};
  bool han = false;
  for (size_t i = 0; i < trimmed.size() && !han; ++i) han = IsHan(CodePoint(trimmed, i));
  if (!han) {
    auto result = dictionary.English(trimmed, limit);
    result.start = offset;
    result.length = trimmed.size();
    return result;
  }
  // Each dictionary word of the selection once, in order, longest match
  // first. A selection of one word shows all its readings (行 xíng, háng);
  // of several, each word's first (most common) reading, so a sentence is
  // not drowned in surnames and rare readings.
  Translation result;
  result.chinese = true;
  result.start = offset;
  result.length = trimmed.size();
  result.query = std::wstring(trimmed.substr(0, std::min<size_t>(trimmed.size(), 24)));
  if (trimmed.size() > 24) result.query += L"\x2026";
  std::vector<std::vector<Word>> segments;
  std::vector<std::wstring> seen;
  for (size_t i = 0; i < trimmed.size();) {
    if (!IsHan(CodePoint(trimmed, i))) { ++i; continue; }
    const auto match = dictionary.Chinese(trimmed.substr(i, 40), 4);
    if (!match.length) { ++i; continue; }
    std::vector<Word> readings;
    for (const auto& word : match.words) {
      if (word.headword.size() != match.length) break;
      const auto key = word.headword + L"[" + word.pinyin + L"]";
      if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
      seen.push_back(key);
      readings.push_back(word);
    }
    if (!readings.empty()) segments.push_back(std::move(readings));
    i += match.length;
  }
  for (auto& readings : segments) {
    const size_t keep = segments.size() == 1 ? readings.size() : 1;
    for (size_t j = 0; j < readings.size(); ++j) {
      if (j < keep && result.words.size() < limit) result.words.push_back(std::move(readings[j]));
      else ++result.more;
    }
  }
  return result;
}

} // namespace winmr::dictionary
