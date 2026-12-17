/************************************************************************
 *
 *  WinMR - Emoji Shortcodes
 *
 *  FILE:      emoji.cpp
 *
 *  PURPOSE:   The shortcode table (names as GitHub spells them) and the
 *             replacement used on ordinary text; code is never touched.
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#include "emoji.h"

#include <unordered_map>

namespace winmr {

namespace {

struct Entry {
  std::wstring_view name;
  std::wstring_view emoji;
};

constexpr Entry Table[] = {
  // Faces
  {L"smile", L"😄"}, {L"smiley", L"😃"}, {L"grinning", L"😀"}, {L"grin", L"😁"}, {L"laughing", L"😆"},
  {L"satisfied", L"😆"}, {L"joy", L"😂"}, {L"rofl", L"🤣"}, {L"sweat_smile", L"😅"}, {L"blush", L"😊"},
  {L"innocent", L"😇"}, {L"slightly_smiling_face", L"🙂"}, {L"upside_down_face", L"🙃"}, {L"wink", L"😉"},
  {L"relieved", L"😌"}, {L"heart_eyes", L"😍"}, {L"kissing_heart", L"😘"}, {L"kissing", L"😗"},
  {L"relaxed", L"☺️"}, {L"yum", L"😋"}, {L"stuck_out_tongue", L"😛"}, {L"stuck_out_tongue_winking_eye", L"😜"},
  {L"zany_face", L"🤪"}, {L"sunglasses", L"😎"}, {L"nerd_face", L"🤓"}, {L"monocle_face", L"🧐"},
  {L"star_struck", L"🤩"}, {L"partying_face", L"🥳"}, {L"hugs", L"🤗"}, {L"thinking", L"🤔"},
  {L"shushing_face", L"🤫"}, {L"zipper_mouth_face", L"🤐"}, {L"money_mouth_face", L"🤑"},
  {L"neutral_face", L"😐"}, {L"expressionless", L"😑"}, {L"no_mouth", L"😶"}, {L"smirk", L"😏"},
  {L"unamused", L"😒"}, {L"roll_eyes", L"🙄"}, {L"grimacing", L"😬"}, {L"lying_face", L"🤥"},
  {L"pensive", L"😔"}, {L"sleepy", L"😪"}, {L"sleeping", L"😴"}, {L"mask", L"😷"},
  {L"face_with_thermometer", L"🤒"}, {L"face_with_head_bandage", L"🤕"}, {L"nauseated_face", L"🤢"},
  {L"vomiting_face", L"🤮"}, {L"sneezing_face", L"🤧"}, {L"hot_face", L"🥵"}, {L"cold_face", L"🥶"},
  {L"woozy_face", L"🥴"}, {L"dizzy_face", L"😵"}, {L"exploding_head", L"🤯"}, {L"cowboy_hat_face", L"🤠"},
  {L"confused", L"😕"}, {L"worried", L"😟"}, {L"slightly_frowning_face", L"🙁"}, {L"frowning_face", L"☹️"},
  {L"open_mouth", L"😮"}, {L"hushed", L"😯"}, {L"astonished", L"😲"}, {L"flushed", L"😳"},
  {L"pleading_face", L"🥺"}, {L"cry", L"😢"}, {L"sob", L"😭"}, {L"scream", L"😱"}, {L"confounded", L"😖"},
  {L"persevere", L"😣"}, {L"disappointed", L"😞"}, {L"sweat", L"😓"}, {L"weary", L"😩"},
  {L"tired_face", L"😫"}, {L"yawning_face", L"🥱"}, {L"triumph", L"😤"}, {L"rage", L"😡"}, {L"angry", L"😠"},
  {L"smiling_imp", L"😈"}, {L"imp", L"👿"}, {L"skull", L"💀"}, {L"hankey", L"💩"}, {L"poop", L"💩"},
  {L"clown_face", L"🤡"}, {L"japanese_ogre", L"👹"}, {L"ghost", L"👻"}, {L"alien", L"👽"}, {L"robot", L"🤖"},
  {L"see_no_evil", L"🙈"}, {L"hear_no_evil", L"🙉"}, {L"speak_no_evil", L"🙊"}, {L"smiley_cat", L"😺"},
  // Hearts and symbols of feeling
  {L"heart", L"❤️"}, {L"orange_heart", L"🧡"}, {L"yellow_heart", L"💛"}, {L"green_heart", L"💚"},
  {L"blue_heart", L"💙"}, {L"purple_heart", L"💜"}, {L"black_heart", L"🖤"}, {L"white_heart", L"🤍"},
  {L"brown_heart", L"🤎"}, {L"broken_heart", L"💔"}, {L"heavy_heart_exclamation", L"❣️"},
  {L"two_hearts", L"💕"}, {L"revolving_hearts", L"💞"}, {L"heartbeat", L"💓"}, {L"heartpulse", L"💗"},
  {L"sparkling_heart", L"💖"}, {L"cupid", L"💘"}, {L"gift_heart", L"💝"}, {L"100", L"💯"}, {L"anger", L"💢"},
  {L"boom", L"💥"}, {L"collision", L"💥"}, {L"dizzy", L"💫"}, {L"sweat_drops", L"💦"}, {L"zzz", L"💤"},
  {L"speech_balloon", L"💬"}, {L"thought_balloon", L"💭"},
  // Hands and people
  {L"wave", L"👋"}, {L"raised_back_of_hand", L"🤚"}, {L"raised_hand", L"✋"}, {L"hand", L"✋"},
  {L"vulcan_salute", L"🖖"}, {L"ok_hand", L"👌"}, {L"v", L"✌️"}, {L"crossed_fingers", L"🤞"},
  {L"metal", L"🤘"}, {L"call_me_hand", L"🤙"}, {L"point_left", L"👈"}, {L"point_right", L"👉"},
  {L"point_up_2", L"👆"}, {L"point_down", L"👇"}, {L"point_up", L"☝️"}, {L"+1", L"👍"},
  {L"thumbsup", L"👍"}, {L"-1", L"👎"}, {L"thumbsdown", L"👎"}, {L"fist", L"✊"}, {L"facepunch", L"👊"},
  {L"punch", L"👊"}, {L"fist_oncoming", L"👊"}, {L"clap", L"👏"}, {L"raised_hands", L"🙌"},
  {L"open_hands", L"👐"}, {L"handshake", L"🤝"}, {L"pray", L"🙏"}, {L"writing_hand", L"✍️"},
  {L"nail_care", L"💅"}, {L"selfie", L"🤳"}, {L"muscle", L"💪"}, {L"brain", L"🧠"}, {L"eyes", L"👀"},
  {L"eye", L"👁️"}, {L"ear", L"👂"}, {L"nose", L"👃"}, {L"tongue", L"👅"}, {L"lips", L"👄"},
  {L"footprints", L"👣"}, {L"baby", L"👶"}, {L"boy", L"👦"}, {L"girl", L"👧"}, {L"man", L"👨"},
  {L"woman", L"👩"}, {L"older_man", L"👴"}, {L"older_woman", L"👵"}, {L"family", L"👪"},
  {L"couple", L"👫"}, {L"bust_in_silhouette", L"👤"}, {L"busts_in_silhouette", L"👥"}, {L"bow", L"🙇"},
  {L"facepalm", L"🤦"}, {L"shrug", L"🤷"}, {L"technologist", L"🧑‍💻"}, {L"man_technologist", L"👨‍💻"},
  {L"woman_technologist", L"👩‍💻"}, {L"construction_worker", L"👷"}, {L"runner", L"🏃"},
  {L"running", L"🏃"}, {L"walking", L"🚶"}, {L"dancer", L"💃"},
  // Nature and weather
  {L"fire", L"🔥"}, {L"star", L"⭐"}, {L"star2", L"🌟"}, {L"sparkles", L"✨"}, {L"zap", L"⚡"},
  {L"sunny", L"☀️"}, {L"partly_sunny", L"⛅"}, {L"cloud", L"☁️"}, {L"umbrella", L"☔"},
  {L"snowflake", L"❄️"}, {L"snowman", L"⛄"}, {L"droplet", L"💧"}, {L"cyclone", L"🌀"}, {L"foggy", L"🌁"},
  {L"rainbow", L"🌈"}, {L"ocean", L"🌊"}, {L"crescent_moon", L"🌙"}, {L"earth_africa", L"🌍"},
  {L"earth_americas", L"🌎"}, {L"earth_asia", L"🌏"}, {L"globe_with_meridians", L"🌐"},
  {L"world_map", L"🗺️"}, {L"mountain", L"⛰️"}, {L"volcano", L"🌋"}, {L"camping", L"🏕️"},
  {L"beach_umbrella", L"🏖️"}, {L"desert", L"🏜️"}, {L"sunrise", L"🌅"}, {L"night_with_stars", L"🌃"},
  {L"milky_way", L"🌌"}, {L"seedling", L"🌱"}, {L"evergreen_tree", L"🌲"}, {L"deciduous_tree", L"🌳"},
  {L"palm_tree", L"🌴"}, {L"cactus", L"🌵"}, {L"four_leaf_clover", L"🍀"}, {L"maple_leaf", L"🍁"},
  {L"fallen_leaf", L"🍂"}, {L"leaves", L"🍃"}, {L"rose", L"🌹"}, {L"sunflower", L"🌻"}, {L"tulip", L"🌷"},
  {L"cherry_blossom", L"🌸"}, {L"mushroom", L"🍄"}, {L"microbe", L"🦠"},
  // Animals
  {L"dog", L"🐶"}, {L"cat", L"🐱"}, {L"mouse", L"🐭"}, {L"rabbit", L"🐰"}, {L"fox_face", L"🦊"},
  {L"bear", L"🐻"}, {L"panda_face", L"🐼"}, {L"koala", L"🐨"}, {L"tiger", L"🐯"}, {L"lion", L"🦁"},
  {L"cow", L"🐮"}, {L"pig", L"🐷"}, {L"frog", L"🐸"}, {L"monkey_face", L"🐵"}, {L"chicken", L"🐔"},
  {L"penguin", L"🐧"}, {L"bird", L"🐦"}, {L"owl", L"🦉"}, {L"snake", L"🐍"}, {L"turtle", L"🐢"},
  {L"octopus", L"🐙"}, {L"whale", L"🐳"}, {L"dolphin", L"🐬"}, {L"fish", L"🐟"}, {L"crab", L"🦀"},
  {L"bug", L"🐛"}, {L"ant", L"🐜"}, {L"bee", L"🐝"}, {L"honeybee", L"🐝"}, {L"beetle", L"🪲"},
  {L"lady_beetle", L"🐞"}, {L"butterfly", L"🦋"}, {L"spider", L"🕷️"}, {L"unicorn", L"🦄"},
  // Food and drink
  {L"apple", L"🍎"}, {L"green_apple", L"🍏"}, {L"banana", L"🍌"}, {L"grapes", L"🍇"},
  {L"watermelon", L"🍉"}, {L"lemon", L"🍋"}, {L"cherries", L"🍒"}, {L"strawberry", L"🍓"}, {L"peach", L"🍑"},
  {L"pineapple", L"🍍"}, {L"tomato", L"🍅"}, {L"avocado", L"🥑"}, {L"carrot", L"🥕"}, {L"corn", L"🌽"},
  {L"hot_pepper", L"🌶️"}, {L"bread", L"🍞"}, {L"cheese", L"🧀"}, {L"hamburger", L"🍔"}, {L"fries", L"🍟"},
  {L"pizza", L"🍕"}, {L"hotdog", L"🌭"}, {L"taco", L"🌮"}, {L"burrito", L"🌯"}, {L"popcorn", L"🍿"},
  {L"sushi", L"🍣"}, {L"ramen", L"🍜"}, {L"spaghetti", L"🍝"}, {L"cake", L"🍰"}, {L"birthday", L"🎂"},
  {L"cookie", L"🍪"}, {L"doughnut", L"🍩"}, {L"chocolate_bar", L"🍫"}, {L"candy", L"🍬"},
  {L"coffee", L"☕"}, {L"tea", L"🍵"}, {L"beer", L"🍺"}, {L"beers", L"🍻"}, {L"wine_glass", L"🍷"},
  {L"cocktail", L"🍸"}, {L"champagne", L"🍾"},
  // Activities and celebrations
  {L"soccer", L"⚽"}, {L"basketball", L"🏀"}, {L"football", L"🏈"}, {L"baseball", L"⚾"},
  {L"tennis", L"🎾"}, {L"golf", L"⛳"}, {L"bowling", L"🎳"}, {L"trophy", L"🏆"}, {L"medal_sports", L"🏅"},
  {L"1st_place_medal", L"🥇"}, {L"2nd_place_medal", L"🥈"}, {L"3rd_place_medal", L"🥉"}, {L"dart", L"🎯"},
  {L"video_game", L"🎮"}, {L"joystick", L"🕹️"}, {L"game_die", L"🎲"}, {L"jigsaw", L"🧩"}, {L"art", L"🎨"},
  {L"musical_note", L"🎵"}, {L"notes", L"🎶"}, {L"headphones", L"🎧"}, {L"microphone", L"🎤"},
  {L"guitar", L"🎸"}, {L"movie_camera", L"🎥"}, {L"clapper", L"🎬"}, {L"ticket", L"🎫"}, {L"tada", L"🎉"},
  {L"confetti_ball", L"🎊"}, {L"balloon", L"🎈"}, {L"gift", L"🎁"}, {L"ribbon", L"🎀"},
  {L"christmas_tree", L"🎄"}, {L"jack_o_lantern", L"🎃"}, {L"crown", L"👑"}, {L"tophat", L"🎩"},
  {L"mortar_board", L"🎓"}, {L"eyeglasses", L"👓"}, {L"dark_sunglasses", L"🕶️"}, {L"necktie", L"👔"},
  {L"shirt", L"👕"}, {L"tshirt", L"👕"}, {L"jeans", L"👖"}, {L"lipstick", L"💄"}, {L"ring", L"💍"},
  {L"gem", L"💎"},
  // Travel and places
  {L"car", L"🚗"}, {L"taxi", L"🚕"}, {L"bus", L"🚌"}, {L"truck", L"🚚"}, {L"bike", L"🚲"},
  {L"train2", L"🚆"}, {L"airplane", L"✈️"}, {L"rocket", L"🚀"}, {L"ship", L"🚢"}, {L"anchor", L"⚓"},
  {L"construction", L"🚧"}, {L"rotating_light", L"🚨"}, {L"traffic_light", L"🚥"},
  {L"vertical_traffic_light", L"🚦"}, {L"checkered_flag", L"🏁"}, {L"triangular_flag_on_post", L"🚩"},
  {L"white_flag", L"🏳️"}, {L"black_flag", L"🏴"}, {L"rainbow_flag", L"🏳️‍🌈"}, {L"pirate_flag", L"🏴‍☠️"},
  {L"house", L"🏠"}, {L"office", L"🏢"}, {L"hospital", L"🏥"}, {L"school", L"🏫"}, {L"satellite", L"📡"},
  // Objects
  {L"watch", L"⌚"}, {L"iphone", L"📱"}, {L"computer", L"💻"}, {L"keyboard", L"⌨️"},
  {L"desktop_computer", L"🖥️"}, {L"printer", L"🖨️"}, {L"computer_mouse", L"🖱️"}, {L"floppy_disk", L"💾"},
  {L"cd", L"💿"}, {L"dvd", L"📀"}, {L"camera", L"📷"}, {L"tv", L"📺"}, {L"radio", L"📻"},
  {L"telephone_receiver", L"📞"}, {L"phone", L"☎️"}, {L"telephone", L"☎️"}, {L"battery", L"🔋"},
  {L"electric_plug", L"🔌"}, {L"bulb", L"💡"}, {L"flashlight", L"🔦"}, {L"candle", L"🕯️"},
  {L"moneybag", L"💰"}, {L"dollar", L"💵"}, {L"credit_card", L"💳"}, {L"wrench", L"🔧"}, {L"hammer", L"🔨"},
  {L"hammer_and_wrench", L"🛠️"}, {L"nut_and_bolt", L"🔩"}, {L"gear", L"⚙️"}, {L"toolbox", L"🧰"},
  {L"magnet", L"🧲"}, {L"bricks", L"🧱"}, {L"abacus", L"🧮"}, {L"axe", L"🪓"}, {L"bomb", L"💣"},
  {L"hocho", L"🔪"}, {L"knife", L"🔪"}, {L"dagger", L"🗡️"}, {L"crossed_swords", L"⚔️"}, {L"shield", L"🛡️"},
  {L"bow_and_arrow", L"🏹"}, {L"link", L"🔗"}, {L"chains", L"⛓️"}, {L"paperclip", L"📎"},
  {L"scissors", L"✂️"}, {L"lock", L"🔒"}, {L"unlock", L"🔓"}, {L"lock_with_ink_pen", L"🔏"},
  {L"closed_lock_with_key", L"🔐"}, {L"key", L"🔑"}, {L"old_key", L"🗝️"}, {L"mag", L"🔍"},
  {L"mag_right", L"🔎"}, {L"microscope", L"🔬"}, {L"telescope", L"🔭"}, {L"test_tube", L"🧪"},
  {L"dna", L"🧬"}, {L"pill", L"💊"}, {L"syringe", L"💉"}, {L"package", L"📦"}, {L"mailbox", L"📫"},
  {L"email", L"📧"}, {L"envelope", L"✉️"}, {L"inbox_tray", L"📥"}, {L"outbox_tray", L"📤"},
  {L"memo", L"📝"}, {L"pencil", L"📝"}, {L"pencil2", L"✏️"}, {L"pen", L"🖊️"}, {L"book", L"📖"},
  {L"open_book", L"📖"}, {L"books", L"📚"}, {L"notebook", L"📓"}, {L"ledger", L"📒"},
  {L"closed_book", L"📕"}, {L"green_book", L"📗"}, {L"blue_book", L"📘"}, {L"orange_book", L"📙"},
  {L"page_facing_up", L"📄"}, {L"page_with_curl", L"📃"}, {L"bookmark", L"🔖"}, {L"bookmark_tabs", L"📑"},
  {L"label", L"🏷️"}, {L"newspaper", L"📰"}, {L"clipboard", L"📋"}, {L"calendar", L"📆"}, {L"date", L"📅"},
  {L"card_index", L"📇"}, {L"chart_with_upwards_trend", L"📈"}, {L"chart_with_downwards_trend", L"📉"},
  {L"bar_chart", L"📊"}, {L"pushpin", L"📌"}, {L"round_pushpin", L"📍"}, {L"straight_ruler", L"📏"},
  {L"triangular_ruler", L"📐"}, {L"file_folder", L"📁"}, {L"open_file_folder", L"📂"},
  {L"card_file_box", L"🗃️"}, {L"wastebasket", L"🗑️"}, {L"hourglass", L"⌛"},
  {L"hourglass_flowing_sand", L"⏳"}, {L"alarm_clock", L"⏰"}, {L"stopwatch", L"⏱️"},
  {L"timer_clock", L"⏲️"}, {L"bell", L"🔔"}, {L"no_bell", L"🔕"}, {L"loudspeaker", L"📢"}, {L"mega", L"📣"},
  {L"mute", L"🔇"}, {L"speaker", L"🔈"}, {L"sound", L"🔉"}, {L"loud_sound", L"🔊"},
  // Marks and signs
  {L"white_check_mark", L"✅"}, {L"heavy_check_mark", L"✔️"}, {L"ballot_box_with_check", L"☑️"},
  {L"x", L"❌"}, {L"negative_squared_cross_mark", L"❎"}, {L"heavy_multiplication_x", L"✖️"},
  {L"heavy_plus_sign", L"➕"}, {L"heavy_minus_sign", L"➖"}, {L"heavy_division_sign", L"➗"},
  {L"question", L"❓"}, {L"grey_question", L"❔"}, {L"exclamation", L"❗"}, {L"heavy_exclamation_mark", L"❗"},
  {L"grey_exclamation", L"❕"}, {L"bangbang", L"‼️"}, {L"interrobang", L"⁉️"}, {L"warning", L"⚠️"},
  {L"no_entry", L"⛔"}, {L"no_entry_sign", L"🚫"}, {L"stop_sign", L"🛑"}, {L"information_source", L"ℹ️"},
  {L"recycle", L"♻️"}, {L"atom_symbol", L"⚛️"}, {L"infinity", L"♾️"}, {L"peace_symbol", L"☮️"},
  {L"yin_yang", L"☯️"}, {L"radioactive", L"☢️"}, {L"biohazard", L"☣️"}, {L"new", L"🆕"}, {L"free", L"🆓"},
  {L"up", L"🆙"}, {L"cool", L"🆒"}, {L"ok", L"🆗"}, {L"sos", L"🆘"}, {L"top", L"🔝"}, {L"soon", L"🔜"},
  {L"back", L"🔙"}, {L"end", L"🔚"}, {L"on", L"🔛"}, {L"red_circle", L"🔴"}, {L"orange_circle", L"🟠"},
  {L"yellow_circle", L"🟡"}, {L"green_circle", L"🟢"}, {L"large_blue_circle", L"🔵"},
  {L"blue_circle", L"🔵"}, {L"purple_circle", L"🟣"}, {L"black_circle", L"⚫"}, {L"white_circle", L"⚪"},
  {L"red_square", L"🟥"}, {L"orange_square", L"🟧"}, {L"yellow_square", L"🟨"}, {L"green_square", L"🟩"},
  {L"blue_square", L"🟦"}, {L"large_orange_diamond", L"🔶"}, {L"large_blue_diamond", L"🔷"},
  {L"small_orange_diamond", L"🔸"}, {L"small_blue_diamond", L"🔹"}, {L"arrow_right", L"➡️"},
  {L"arrow_left", L"⬅️"}, {L"arrow_up", L"⬆️"}, {L"arrow_down", L"⬇️"}, {L"arrow_upper_right", L"↗️"},
  {L"arrow_lower_right", L"↘️"}, {L"arrow_heading_up", L"⤴️"}, {L"arrow_heading_down", L"⤵️"},
  {L"arrows_counterclockwise", L"🔄"}, {L"repeat", L"🔁"}, {L"arrow_forward", L"▶️"},
  {L"arrow_backward", L"◀️"}, {L"fast_forward", L"⏩"}, {L"rewind", L"⏪"}, {L"pause_button", L"⏸️"},
  {L"stop_button", L"⏹️"}, {L"record_button", L"⏺️"}, {L"play_or_pause_button", L"⏯️"},
  {L"heavy_dollar_sign", L"💲"}, {L"copyright", L"©️"}, {L"registered", L"®️"}, {L"tm", L"™️"},
  {L"hash", L"#️⃣"}, {L"zero", L"0️⃣"}, {L"one", L"1️⃣"}, {L"two", L"2️⃣"}, {L"three", L"3️⃣"},
  {L"four", L"4️⃣"}, {L"five", L"5️⃣"}, {L"six", L"6️⃣"}, {L"seven", L"7️⃣"}, {L"eight", L"8️⃣"},
  {L"nine", L"9️⃣"}, {L"keycap_ten", L"🔟"},
};

bool NameCharacter(wchar_t ch) {
  return (ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9') || ch == L'_' || ch == L'+' || ch == L'-';
}

} // namespace

std::wstring_view Emoji(std::wstring_view name) {
  static const auto lookup = [] {
    std::unordered_map<std::wstring_view, std::wstring_view> map;
    for (const auto& entry : Table) map.emplace(entry.name, entry.emoji);
    return map;
  }();
  const auto found = lookup.find(name);
  return found == lookup.end() ? std::wstring_view{} : found->second;
}

std::wstring ReplaceEmoji(std::wstring_view text) {
  std::wstring result;
  size_t copied = 0;
  for (auto open = text.find(L':'); open != std::wstring_view::npos;) {
    size_t close = open + 1;
    while (close < text.size() && close - open <= 40 && NameCharacter(text[close])) ++close;
    if (close >= text.size() || text[close] != L':') {
      open = text.find(L':', close);
      continue;
    }
    const auto emoji = close > open + 1 ? Emoji(text.substr(open + 1, close - open - 1)) : std::wstring_view{};
    if (emoji.empty()) {
      // The closing colon may open the next shortcode: "a:b:smile:".
      open = close;
      continue;
    }
    result.append(text.substr(copied, open - copied));
    result.append(emoji);
    copied = close + 1;
    open = text.find(L':', copied);
  }
  if (!copied) return std::wstring(text);
  result.append(text.substr(copied));
  return result;
}

} // namespace winmr
