/************************************************************************
 *
 *  WinMR - Dictionary Unit Test
 *
 *  FILE:      dictionary_test.cpp
 *
 *  PURPOSE:   Checks the CC-CEDICT parsing and both lookups on a small
 *             dictionary: the longest Chinese word first, traditional
 *             text shown simplified, pinyin tone marks, English senses
 *             and inflections, word counts and verbs in the ranking, the
 *             word under a position and selection splitting. When
 *             native/cedict is present, also loads the real dictionary
 *             (with its word counts when there) and checks common words.
 *
 *             Run by CTest as dictionary_lookup (build.ps1 -Test).
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "dictionary.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using namespace winmr::dictionary;

void Check(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}

bool Lists(const Translation& result, std::wstring_view headword, size_t within) {
  for (size_t i = 0; i < result.words.size() && i < within; ++i) {
    if (result.words[i].headword == headword) return true;
  }
  return false;
}

const char* Sample =
  "\xEF\xBB\xBF# CC-CEDICT\n"
  "# comment lines are skipped\n"
  "中 中 [zhong1] /China/Chinese/surname Zhong/\n"
  "中國 中国 [Zhong1 guo2] /China/\n"
  "中國人 中国人 [Zhong1 guo2 ren2] /Chinese person/\n"
  "人 人 [ren2] /person/people/CL:個|个[ge4]/\n"
  "喫 吃 [chi1] /to eat/to consume/\n"
  "吃飯 吃饭 [chi1 fan4] /to have a meal/to eat/\n"
  "書 书 [shu1] /book/letter/\n"
  "女 女 [nu:3] /female/woman/\n"
  "綠 绿 [lu:4] /green/\n"
  "好 好 [hao3] /good/well/\n"
  "好 好 [hao4] /to be fond of/\n"
  "了 了 [le5] /(completed action marker)/\n"
  "樓 楼 [lou2] /house with more than one story/storied building/floor/\n"
  "跑 跑 [pao3] /to run/\n"
  "看 看 [kan4] /to see/to look at/to read/\n"
  "樣子 样子 [yang4 zi5] /appearance/look/\n"
  "模樣 模样 [mu2 yang4] /look/style/\n"
  "幸福 幸福 [xing4 fu2] /happiness/happy/blessed/\n"
  "broken line without brackets\n";

void CheckSample() {
  const Dictionary dictionary(Sample);
  Check(dictionary.Size() == 18, "wrong entry count " + std::to_string(dictionary.Size()));

  auto result = dictionary.Chinese(L"中国人很好");
  Check(result.chinese && result.length == 3 && result.query == L"中国人", "longest Chinese match");
  Check(result.words.size() == 3 && result.words[0].headword == L"中国人" && result.words[1].headword == L"中国" &&
    result.words[2].headword == L"中", "Chinese matches longest first");
  Check(result.words[1].pinyin == L"Zhōng guó", "pinyin of a name");
  Check(result.words[2].senses.size() == 3 && result.words[2].senses[0] == L"China", "senses");

  result = dictionary.Chinese(L"中國");
  Check(result.words.size() == 2 && result.length == 2 && result.words[0].headword == L"中国",
    "traditional text shown simplified");
  Check(dictionary.Chinese(L"人").words[0].senses[2] == L"CL:个[ge4]", "references shown simplified");
  Check(dictionary.Chinese(L"xyz").words.empty(), "no match");

  Check(PinyinMarks(L"nu:3 lu:4 hao3 le5 lou2 xue2 gui4 zhuang4") == L"nǚ lǜ hǎo le lóu xué guì zhuàng",
    "pinyin marks");
  Check(PinyinMarks(L"Ai4 er3 lan2 r5") == L"Ài ěr lán r", "pinyin case and neutral");

  result = dictionary.English(L"eat");
  Check(!result.words.empty() && result.words[0].headword == L"吃", "eat");
  Check(Lists(result, L"吃饭", 3), "eat inside a sense");
  Check(dictionary.English(L"eating").query == L"eat", "eating stem");
  Check(dictionary.English(L"Books").words[0].headword == L"书", "plural");
  Check(dictionary.English(L"running").words[0].headword == L"跑", "doubled consonant");
  Check(dictionary.English(L"happy").words[0].headword == L"幸福", "later sense");
  Check(dictionary.English(L"people").words[0].headword == L"人", "noun");
  Check(dictionary.English(L"zebra").words.empty(), "unknown English");
  Check(dictionary.English(L"ge4").words.empty(), "classifier note is no key");

  const std::wstring text = L"He said 中国人 are well-known.";
  auto target = WordAt(text, 9);
  Check(target.chinese && target.start == 9 && target.length == text.size() - 9, "Chinese target");
  target = WordAt(text, 4);
  Check(!target.chinese && target.start == 3 && target.length == 4, "English target");
  Check(WordAt(text, 2).length == 0, "space is no target");

  result = TranslateAt(dictionary, text, 1);
  Check(result.words.empty() && result.start == 0 && result.length == 2, "He has no translation");
  result = TranslateAt(dictionary, text, 8);
  Check(result.start == 8 && result.length == 3 && result.words[0].headword == L"中国人", "Chinese at a position");
  result = TranslateAt(dictionary, text, 17);
  Check(result.start == 16 && result.length == 4 && result.words[0].headword == L"好", "well inside well-known");

  result = TranslateText(dictionary, L"  中国人吃饭，中国人好  ");
  Check(result.chinese && result.start == 2 && result.words.size() == 3 && result.words[0].headword == L"中国人" &&
    result.words[1].headword == L"吃饭" && result.words[2].headword == L"好" && result.words[2].pinyin == L"hǎo" &&
    result.more == 1, "selection split once each, first reading only");
  result = TranslateText(dictionary, L"好");
  Check(result.words.size() == 2 && result.words[1].pinyin == L"hào", "one-word selection shows every reading");
  result = TranslateText(dictionary, L" Eat ");
  Check(!result.chinese && result.words[0].headword == L"吃", "English selection");

  // Without counts the nouns win "look"; with them the common verb 看
  // ("to look at") does, and the best noun follows it.
  Dictionary counted(Sample);
  Check(counted.AddFrequencies("看 66641 v\n样子 5676 n\n模样 900 n\nnot-a-word x\n") == 3, "counted entries");
  result = counted.English(L"look");
  Check(result.words.size() == 3 && result.words[0].headword == L"看" && result.words[1].headword == L"样子",
    "counts and the verb first, then a noun");
  Check(dictionary.English(L"look").words[0].headword != L"看", "no counts, no common verb");

  bool threw = false;
  try { Dictionary empty("# nothing\n"); } catch (const std::runtime_error&) { threw = true; }
  Check(threw, "empty dictionary accepted");
}

#ifdef WINMR_CEDICT
void CheckReal() {
  const auto start = std::chrono::steady_clock::now();
  const auto dictionary = Dictionary::Load(WINMR_CEDICT);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  std::cout << "CC-CEDICT: " << dictionary->Size() << " entries loaded in " << ms << " ms\n";
  Check(dictionary->Size() > 100000, "real dictionary too small");

  auto result = dictionary->Chinese(L"中华人民共和国成立");
  Check(result.query == L"中华人民共和国", "longest real Chinese word");
  Check(Lists(dictionary->Chinese(L"中国"), L"中国", 1), "中国");
  const struct { const wchar_t* english; const wchar_t* chinese; size_t within; } words[] = {
    {L"eat", L"吃", 3}, {L"book", L"书", 3}, {L"water", L"水", 3}, {L"computer", L"电脑", 3},
    {L"love", L"爱", 3}, {L"China", L"中国", 3}, {L"eating", L"吃", 3}, {L"books", L"书籍", 4},
  };
  for (const auto& word : words) {
    std::string name;
    for (const wchar_t* c = word.english; *c; ++c) name += static_cast<char>(*c);   // ASCII
    Check(Lists(dictionary->English(word.english), word.chinese, word.within), "real English lookup " + name);
  }
  if (std::filesystem::exists(std::filesystem::path(WINMR_CEDICT).parent_path() / FrequencyFileName)) {
    const struct { const wchar_t* english; const wchar_t* chinese; } counted[] = {
      {L"look", L"看"}, {L"see", L"看"}, {L"eat", L"吃"}, {L"write", L"写"}, {L"play", L"玩"}, {L"time", L"时间"},
      {L"happy", L"高兴"}, {L"read", L"看"}, {L"people", L"人"},
    };
    for (const auto& word : counted) {
      std::string name;
      for (const wchar_t* c = word.english; *c; ++c) name += static_cast<char>(*c);
      Check(dictionary->English(word.english).words.at(0).headword == word.chinese, "counted English lookup " + name);
    }
    Check(Lists(dictionary->English(L"look"), L"模样", 2), "a noun for look follows the verb");
  }
}
#endif

} // namespace

int main() {
  try {
    CheckSample();
#ifdef WINMR_CEDICT
    CheckReal();
#endif
    std::cout << "Dictionary tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Dictionary test failed: " << error.what() << "\n";
    return 1;
  }
}
