#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_stats.cpp"
#include "common_keyboard.h"
#include "common_sdcard.h"

#include <SD.h>
#include <PNGdec.h>
#undef INTELSHORT
#undef INTELLONG
#include <AnimatedGIF.h>
#include <algorithm>
#include <ctype.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <string>
#include <vector>

// CYD Application Package Information
#define CYD_APP_NAME       "Fighter Wizard Thief"
#define CYD_APP_VERSION    "1.0.6"
#define CYD_APP_ICON       "art/fwd_fighter.png"
#define CYD_APP_ID "fwd_battle"
// SD card folder that cyd-package.py uploads with the app
#define CYD_APP_ASSETPATH  "/FWD"


namespace {

const uint8_t NO_CHARACTER = 0xFF;
const size_t NAME_BUFFER_SIZE = 24;
const size_t MESSAGE_BUFFER_SIZE = 192;
const uint16_t SCREEN_BACKGROUND = 0x0841;
const uint32_t SCREEN_BACKGROUND_RGB = 0x080808;  // the same color
const uint16_t PANEL_BACKGROUND = 0x2104;
const uint16_t DISABLED_GREY = 0x7BEF;
const uint16_t ACCENT_CYAN = 0x07FF;
const uint16_t PLAYER_GREEN = 0x07E0;
const uint16_t HP_BAR_TOP = 30;
const uint16_t HP_BAR_BOTTOM = 152;
const uint16_t HP_BAR_HEIGHT = HP_BAR_BOTTOM - HP_BAR_TOP;
const uint16_t COMBAT_MESSAGE_Y = 160;
const uint16_t COMBAT_MESSAGE_HEIGHT = 74;
const uint16_t COMBAT_MESSAGE_DURATION_MS = 10000;
const uint16_t TOUCH_DEBOUNCE_MS = 120;
const uint16_t CHARACTER_CELL_TOP = 32;
const uint16_t CHARACTER_CELL_BOTTOM = 205;
const uint8_t NO_ITEM = 0xFF;
const uint8_t MAX_ITEMS = 48;
const uint8_t MAX_OWNED = 99;
const uint8_t UNARMED_DIE_SIDES = 3;
const uint8_t MAX_CHARACTERS = 3;  // as many as fit on the first screen
const uint8_t MAX_MONSTERS = 24;
const char IMAGE_DIRECTORY[] = CYD_APP_ASSETPATH;
const int IMAGE_SIZE = 100;      // images may not be larger than this
const int MIN_IMAGE_SIZE = 16;
const uint16_t DEFAULT_FRAME_MS = 125;  // for GIFs that do not set a time
const uint16_t STILL_ACTION_MS = 3000;  // time for an action without a GIF
const uint8_t MAX_GIF_FAILURES = 3;     // then the still is used instead
const char BACKGROUND_NAME[] = "background";  // background1.png and so on
const int BACKGROUND_WIDTH = SCREEN_WIDTH;    // the only size that is used
const int BACKGROUND_HEIGHT = 180;
const int BACKGROUND_STRIP_ROWS = 10;
const int BACKGROUND_STRIPS = BACKGROUND_HEIGHT / BACKGROUND_STRIP_ROWS;
const uint32_t MIN_FREE_HEAP = 32 * 1024;  // left over for everything else
const uint8_t PROBLEM_ROWS = 14;
const uint8_t MAX_DROPS = 6;
const uint8_t MAX_TRADE_ITEMS = 4;
const uint8_t HIT_DIE_SIDES = 20;
const uint8_t PLAYER_BASE_ARMOR = 10;  // armor class with no armor on
const int THEFT_TARGET = 10;           // a theft must roll more than this
const uint8_t NORMAL_MISS = 100;  // percent of misses that stay misses
const uint8_t DEFAULT_EXTRA_DAMAGE = 5;  // "extra damage" with no number
const uint32_t TRAINING_COST = 10;
const int MAX_SKILL = 99;
const uint32_t XP_PER_LEVEL = 100;
const uint32_t MAX_XP = 99999;
const uint8_t LEVEL_HP_BONUS = 5;
const uint8_t ALL_MONSTERS_LEVEL = 2;  // the last level with every monster
const uint8_t MIN_MONSTER_CHOICE = 2;  // levels never leave fewer monsters
const bool POTION_USES_TURN = true;    // the monster attacks after a potion
const size_t CSV_MAX_FIELDS = 10;
const size_t CSV_FIELD_SIZE = 100;
const uint8_t STORE_ROWS = 5;
const uint8_t STORE_ROW_HEIGHT = 23;
const uint8_t STORE_LIST_Y = 32;
const uint16_t STORE_LIST_WIDTH = 276;
const size_t STORE_LINE_CHARS = 50;
const char SPELL_CASTER[] = "Wizard";  // the only character sold spells
const char SPECIAL_STORE_KEY[] = "dragon scale";  // opens the special shop
const char SAVE_DIRECTORY[] = CYD_APP_ASSETPATH;  // on the SD card
const char SAVE_EXTENSION[] = ".sav";
const char SAVE_TEMP_PATH[] = CYD_APP_ASSETPATH "/save.tmp";
const size_t MAX_SAVE_SIZE = 8192;
const size_t MAX_NAME_LENGTH = 14;  // fits under the picture
const uint8_t SAVE_ROWS = 7;
const uint16_t KEY_RELEASE_MS = 60;  // shorter gaps are the same key press
const uint8_t PROFILE_ROWS = 5;
const uint8_t PROFILE_PAGE_SIZE = PROFILE_ROWS * 2;
const uint8_t SKILL_COUNT = 3;
const uint8_t SKILL_MAGIC = 0;
const uint8_t SKILL_THEFT = 1;
const uint8_t SKILL_FIGHTING = 2;
const char *const SKILL_NAMES[SKILL_COUNT] = {"Magic", "Theft", "Fighting"};

enum class Screen : uint8_t {
    ImageProblems,
    CharacterSelection,
    LoadGame,
    NameEntry,
    Explore,
    Store,
    Profile,
    Combat,
    Picker,
    Training,
    GameOver
};

// What is happening on the battle screen. Every step except Choosing shows
// a message, and nextCombatStep() decides what comes after it.
enum class CombatStep : uint8_t {
    Choosing,      // waiting for the player to choose an action
    Notice,        // a message that does not use a turn
    PlayerTurn,
    MonsterTurn,
    MonsterDies,
    PlayerWins,
    PlayerDies
};

struct Character {
    char name[NAME_BUFFER_SIZE];
    uint8_t startingHp;
};

struct Button {
    int x;
    int y;
    int width;
    int height;
};

// Which monsters take a weapon's extra damage
enum class ExtraDamage : uint8_t {
    Never,
    WhenHurt,       // below full HP
    WhenHalfHealth  // at half HP or less
};

struct StoreItem {
    char name[32];
    char description[CSV_FIELD_SIZE];
    uint8_t healing;      // HP restored, 0 = none
    uint8_t armor;        // armor class bonus, 0 = none
    uint8_t dieSides;     // the X in dX+C, 0 = not a weapon
    uint8_t damageBonus;  // the C in dX+C
    uint32_t price;       // in gold, 0 = cannot be sold back
    bool soldInStore;
    bool soldInSpecialStore;
    uint8_t tradeItems[MAX_TRADE_ITEMS];  // its price in the special store
    uint8_t tradeItemCount;
    bool isSpell;         // known or not known, and can never be sold

    // Read from the "special" column by parseSpecial()
    uint8_t missPercent;             // miss=0.5 is 50, miss=0 is 0
    char versusMonster[NAME_BUFFER_SIZE];  // dragon+1
    uint8_t versusDamage;
    ExtraDamage extraDamageWhen;     // +5 extra damage on ...
    uint8_t extraDamage;
    int8_t skillBonus[SKILL_COUNT];  // theft+5, while the spell is known
    uint8_t boostDamage;             // +2 damage for 3 turns
    uint8_t poisonDamage;            // 1 damage for 3 turns
    uint8_t effectTurns;             // turns for either of the two above
    char tradeFor[16];               // trade for armor
};

enum class StoreTab : uint8_t {
    Items,
    Spells,
    Owned,
    Special,  // the special store, which has no tabs
    Weapons,  // these three are the lists opened during a battle
    Potions,
    CastSpells
};

struct Monster {
    char name[NAME_BUFFER_SIZE];
    int8_t attack;        // added to the d20 roll to hit
    uint8_t dieSides;
    uint8_t damageBonus;
    uint8_t armor;
    uint8_t hp;
    uint8_t drops[MAX_DROPS];
    uint8_t dropCount;
    uint8_t poisonSpell;  // spell a hit applies to the player, or NO_ITEM
    uint16_t frequency;   // chance compared with the other monsters
    uint32_t gold;
    uint32_t xp;
};

struct StoreState {
    StoreTab tab;
    uint8_t list[MAX_ITEMS];
    uint8_t listCount;
    uint8_t firstRow;
    uint8_t selected;
    char message[48];
};

struct GameState {
    Screen screen;
    uint8_t playerIndex;
    uint8_t monsterIndex;
    uint8_t playerStartingHp;
    uint8_t playerHp;
    uint8_t monsterStartingHp;
    uint8_t monsterHp;
    char playerName[NAME_BUFFER_SIZE];  // the character type
    char characterName[MAX_NAME_LENGTH + 1];  // typed in by the player
    char monsterName[NAME_BUFFER_SIZE];
    char combatMessage[MESSAGE_BUFFER_SIZE];
    CombatStep combatStep;
    uint32_t combatStepStartedAt;
    uint32_t gold;
    uint32_t xp;  // also sets the level, see playerLevel()
    uint32_t monsterGold;
    uint8_t owned[MAX_ITEMS];  // how many of each item the player has
    uint8_t weapon;
    uint8_t armor;
    int8_t skills[SKILL_COUNT];  // same order as SKILL_NAMES

    // Effects that last a few turns and end with the battle
    uint8_t boostDamage;
    uint8_t boostTurns;
    uint8_t turnBoost;            // boost for the turn being played
    uint8_t playerPoisonDamage;
    uint8_t playerPoisonTurns;
    uint8_t monsterPoisonDamage;
    uint8_t monsterPoisonTurns;
    char turnNote[48];            // extra line for this turn's message
    bool turnIsAttack;            // show the attack animation for this turn
};

GameState game = {};
StoreState store = {};
StoreItem items[MAX_ITEMS];
uint8_t itemCount = 0;
uint8_t profilePage = 0;
char trainingMessage[48];
Character characters[MAX_CHARACTERS];
Monster monsters[MAX_MONSTERS];
uint8_t characterCount = 0;
uint8_t monsterCount = 0;
bool touchWasDown = false;
uint32_t lastTouchTime = 0;

// ---------------------------------------------------------------------------
// Game data: src/FWD/*.csv is built into the app (see board_build.embed_files
// in platformio.ini). Columns are read by position, not by header name.
// ---------------------------------------------------------------------------

extern "C" {
extern const char itemsCsvStart[] asm("_binary_src_FWD_items_csv_start");
extern const char itemsCsvEnd[] asm("_binary_src_FWD_items_csv_end");
extern const char charactersCsvStart[]
    asm("_binary_src_FWD_characters_csv_start");
extern const char charactersCsvEnd[]
    asm("_binary_src_FWD_characters_csv_end");
extern const char spellsCsvStart[] asm("_binary_src_FWD_spells_csv_start");
extern const char spellsCsvEnd[] asm("_binary_src_FWD_spells_csv_end");
extern const char monstersCsvStart[] asm("_binary_src_FWD_monsters_csv_start");
extern const char monstersCsvEnd[] asm("_binary_src_FWD_monsters_csv_end");
}

struct CsvRow {
    char fields[CSV_MAX_FIELDS][CSV_FIELD_SIZE];
};

CsvRow csvRow;

char *trimText(char *text) {
    while (*text == ' ' || *text == '\t') {
        ++text;
    }
    size_t length = strlen(text);
    while (length > 0 &&
        (text[length - 1] == ' ' || text[length - 1] == '\t')) {
        text[--length] = '\0';
    }
    return text;
}

// Reads one row and moves the cursor to the next one. Handles quoted fields
// that contain commas. Missing fields are left empty.
bool readCsvRow(const char *&cursor, const char *end, CsvRow &row) {
    if (cursor >= end) {
        return false;
    }
    memset(&row, 0, sizeof(row));
    size_t field = 0;
    size_t length = 0;
    bool quoted = false;
    while (cursor < end) {
        char character = *cursor++;
        if (character == '"') {
            if (quoted && cursor < end && *cursor == '"') {
                ++cursor;  // "" inside quotes is one quote character
            } else {
                quoted = !quoted;
                continue;
            }
        } else if (!quoted && character == ',') {
            ++field;
            length = 0;
            continue;
        } else if (!quoted && character == '\n') {
            break;
        } else if (character == '\r') {
            continue;
        }
        if (field < CSV_MAX_FIELDS && length + 1 < CSV_FIELD_SIZE) {
            row.fields[field][length++] = character;
        }
    }
    for (size_t index = 0; index < CSV_MAX_FIELDS; ++index) {
        char *text = row.fields[index];
        char *trimmed = trimText(text);
        memmove(text, trimmed, strlen(trimmed) + 1);
    }
    return true;
}

bool findCsvRow(const char *start, const char *end, const char *name,
    CsvRow &row) {
    const char *cursor = start;
    readCsvRow(cursor, end, row);  // header
    while (readCsvRow(cursor, end, row)) {
        if (strcasecmp(row.fields[0], name) == 0) {
            return true;
        }
    }
    Serial.printf("CSV: no row for %s\n", name);
    return false;
}

// Returns 0 unless the whole field is a number, so an empty price or a trade
// such as "1 dragon Eye" is not a gold price.
uint32_t parseNumber(const char *text) {
    char *end = nullptr;
    unsigned long value = strtoul(text, &end, 10);
    return isdigit(static_cast<unsigned char>(*text)) && *end == '\0'
        ? value : 0;
}

// Reads damage written as dX or dX+C.
void parseDamage(const char *text, uint8_t &dieSides, uint8_t &damageBonus) {
    unsigned sides = 0;
    unsigned bonus = 0;
    dieSides = 0;
    damageBonus = 0;
    if ((*text == 'd' || *text == 'D') &&
        sscanf(text + 1, "%u + %u", &sides, &bonus) >= 1 &&
        sides > 0 && sides + bonus <= 255) {
        dieSides = sides;
        damageBonus = bonus;
    } else if (*text != '\0') {
        Serial.printf("CSV: cannot read damage %s\n", text);
    }
}

int findSkill(const char *name) {
    for (uint8_t skill = 0; skill < SKILL_COUNT; ++skill) {
        if (strcasecmp(name, SKILL_NAMES[skill]) == 0) {
            return skill;
        }
    }
    return -1;
}

// Reads the comma separated features of the "special" column:
//   miss=0.5                      halves the chance to miss, 0 = never misses
//   dragon+1                      extra damage against one monster
//   theft+5                       skill bonus while the spell is known
//   +5 extra damage on ... any damage      monster below full HP
//   extra damage on 1/2 health             monster at half HP or less
//   +2 damage for 3 turns         spell that boosts the player's damage
//   1 damage for 3 turns          spell that poisons
//   trade for armor               the store swaps it for that item
void parseSpecial(char *text, StoreItem &item) {
    item.missPercent = NORMAL_MISS;
    char *position = nullptr;
    for (char *part = strtok_r(text, ",", &position); part != nullptr;
        part = strtok_r(nullptr, ",", &position)) {
        part = trimText(part);
        int amount = 0;
        int turns = 0;
        char *plus = strrchr(part, '+');
        if (sscanf(part, "%d damage for %d turns", &amount, &turns) == 2 &&
            amount > 0 && amount <= 99 && turns > 0 && turns <= 99) {
            (*part == '+' ? item.boostDamage : item.poisonDamage) = amount;
            item.effectTurns = turns;
        } else if (strncasecmp(part, "miss=", 5) == 0) {
            item.missPercent = constrain(atof(part + 5), 0.0, 1.0) * 100 + 0.5;
        } else if (strncasecmp(part, "trade for ", 10) == 0) {
            snprintf(item.tradeFor, sizeof(item.tradeFor), "%s", part + 10);
        } else if (strstr(part, "extra damage on") != nullptr) {
            item.extraDamageWhen = strstr(part, "1/2") != nullptr
                ? ExtraDamage::WhenHalfHealth : ExtraDamage::WhenHurt;
            amount = atoi(part);
            item.extraDamage = amount > 0 && amount <= 99
                ? amount : DEFAULT_EXTRA_DAMAGE;
        } else if (plus != nullptr && plus != part &&
            parseNumber(plus + 1) > 0 && parseNumber(plus + 1) <= 99) {
            amount = parseNumber(plus + 1);
            *plus = '\0';
            int skill = findSkill(trimText(part));
            if (skill >= 0) {
                item.skillBonus[skill] = amount;
            } else {
                snprintf(item.versusMonster, sizeof(item.versusMonster),
                    "%s", part);
                item.versusDamage = amount;
            }
        } else if (*part != '\0') {
            Serial.printf("CSV: %s has unknown special: %s\n", item.name,
                part);
        }
    }
}

uint8_t findItem(const char *name);

// Reads the special store's prices, which are lists of items to trade. Call
// when all items are loaded. An item needed twice is listed twice.
void loadTradeItems() {
    const char *cursor = itemsCsvStart;
    readCsvRow(cursor, itemsCsvEnd, csvRow);  // header
    while (readCsvRow(cursor, itemsCsvEnd, csvRow)) {
        uint8_t index = findItem(csvRow.fields[0]);
        if (index == NO_ITEM || !items[index].soldInSpecialStore) {
            continue;
        }
        StoreItem &item = items[index];
        item.tradeItemCount = 0;
        char *position = nullptr;
        for (char *name = strtok_r(csvRow.fields[5], ",", &position);
            name != nullptr; name = strtok_r(nullptr, ",", &position)) {
            name = trimText(name);
            uint8_t needed = findItem(name);
            if (needed == NO_ITEM || item.tradeItemCount == MAX_TRADE_ITEMS) {
                // Without its full price the item cannot be traded for
                Serial.printf("CSV: %s has a bad trade item: %s\n", item.name,
                    name);
                item.tradeItemCount = 0;
                break;
            }
            item.tradeItems[item.tradeItemCount++] = needed;
        }
    }
}

void loadItems() {
    const char *cursor = itemsCsvStart;
    itemCount = 0;
    readCsvRow(cursor, itemsCsvEnd, csvRow);  // header
    while (readCsvRow(cursor, itemsCsvEnd, csvRow)) {
        if (csvRow.fields[0][0] == '\0') {
            continue;
        }
        if (itemCount == MAX_ITEMS) {
            Serial.println("CSV: too many items, raise MAX_ITEMS");
            break;
        }
        // Name, Description, Healing, Armor, Damage, Price, Special Store,
        // Special
        StoreItem &item = items[itemCount++];
        memset(&item, 0, sizeof(item));
        snprintf(item.name, sizeof(item.name), "%s", csvRow.fields[0]);
        snprintf(item.description, sizeof(item.description), "%s",
            csvRow.fields[1]);
        item.healing = std::min<uint32_t>(255, parseNumber(csvRow.fields[2]));
        item.armor = std::min<uint32_t>(255, parseNumber(csvRow.fields[3]));
        parseDamage(csvRow.fields[4], item.dieSides, item.damageBonus);
        item.price = parseNumber(csvRow.fields[5]);
        // "yes" is sold only by the special store, "droponly" by no store
        item.soldInStore = item.price > 0 &&
            strcasecmp(csvRow.fields[6], "no") == 0;
        item.soldInSpecialStore = strcasecmp(csvRow.fields[6], "yes") == 0;
        parseSpecial(csvRow.fields[7], item);
    }
    loadTradeItems();
    Serial.printf("CSV: %u items\n", static_cast<unsigned>(itemCount));
}

// Adds the spells to the end of the item list.
void loadSpells() {
    const char *cursor = spellsCsvStart;
    readCsvRow(cursor, spellsCsvEnd, csvRow);  // header
    while (readCsvRow(cursor, spellsCsvEnd, csvRow)) {
        if (csvRow.fields[0][0] == '\0') {
            continue;
        }
        if (itemCount == MAX_ITEMS) {
            Serial.println("CSV: too many spells, raise MAX_ITEMS");
            break;
        }
        // Name, Damage, Cost, Special
        StoreItem &spell = items[itemCount++];
        memset(&spell, 0, sizeof(spell));
        snprintf(spell.name, sizeof(spell.name), "%s", csvRow.fields[0]);
        parseDamage(csvRow.fields[1], spell.dieSides, spell.damageBonus);
        spell.price = parseNumber(csvRow.fields[2]);
        snprintf(spell.description, sizeof(spell.description), "%s",
            csvRow.fields[3]);
        spell.soldInStore = spell.price > 0;
        spell.isSpell = true;
        parseSpecial(csvRow.fields[3], spell);
    }
}

bool playerCastsSpells() {
    return strcasecmp(game.playerName, SPELL_CASTER) == 0;
}

uint8_t findItem(const char *name) {
    for (uint8_t index = 0; index < itemCount; ++index) {
        if (strcasecmp(items[index].name, name) == 0) {
            return index;
        }
    }
    return NO_ITEM;
}

bool specialStoreUnlocked() {
    uint8_t key = findItem(SPECIAL_STORE_KEY);
    return key != NO_ITEM && game.owned[key] > 0;
}

void equipItem(uint8_t index) {
    if (items[index].dieSides > 0) {
        game.weapon = index;
    }
    if (items[index].armor > 0) {
        game.armor = index;
    }
}

// Reads skills written as "+1 magic,-1 theft". Skills not listed stay at 0.
void parseSkills(char *text) {
    memset(game.skills, 0, sizeof(game.skills));
    char *position = nullptr;
    for (char *part = strtok_r(text, ",", &position); part != nullptr;
        part = strtok_r(nullptr, ",", &position)) {
        int value = 0;
        char name[16] = "";
        bool known = false;
        if (sscanf(part, "%d %15s", &value, name) == 2) {
            int skill = findSkill(name);
            if (skill >= 0) {
                game.skills[skill] = constrain(value, -MAX_SKILL, MAX_SKILL);
                known = true;
            }
        }
        if (!known) {
            Serial.printf("CSV: cannot read skill %s\n", part);
        }
    }
}

// Gives the player the gold, skills and inventory listed in characters.csv.
// The inventory can name items and spells.
void givePlayerStartingItems() {
    game.gold = 0;
    game.weapon = NO_ITEM;
    game.armor = NO_ITEM;
    memset(game.owned, 0, sizeof(game.owned));
    memset(game.skills, 0, sizeof(game.skills));
    if (!findCsvRow(charactersCsvStart, charactersCsvEnd, game.playerName,
            csvRow)) {
        return;
    }
    game.gold = parseNumber(csvRow.fields[3]);
    parseSkills(csvRow.fields[4]);
    char *position = nullptr;
    for (char *name = strtok_r(csvRow.fields[1], ",", &position);
        name != nullptr; name = strtok_r(nullptr, ",", &position)) {
        name = trimText(name);
        uint8_t index = findItem(name);
        if (index != NO_ITEM) {
            ++game.owned[index];
            equipItem(index);
        } else {
            Serial.printf("CSV: no item or spell named %s\n", name);
        }
    }
}

void loadCharacters() {
    const char *cursor = charactersCsvStart;
    characterCount = 0;
    readCsvRow(cursor, charactersCsvEnd, csvRow);  // header
    while (readCsvRow(cursor, charactersCsvEnd, csvRow)) {
        if (csvRow.fields[0][0] == '\0') {
            continue;
        }
        if (characterCount == MAX_CHARACTERS) {
            Serial.println("CSV: too many characters for the first screen");
            break;
        }
        // Type, Inventory, Hit Points, Gold, Skill
        Character &character = characters[characterCount++];
        snprintf(character.name, sizeof(character.name), "%s",
            csvRow.fields[0]);
        character.startingHp = constrain(parseNumber(csvRow.fields[2]), 1, 255);
    }
}

uint8_t findCharacter(const char *name) {
    for (uint8_t index = 0; index < characterCount; ++index) {
        if (strcasecmp(characters[index].name, name) == 0) {
            return index;
        }
    }
    return NO_CHARACTER;
}

// Total skill bonus from the spells the player knows.
int spellSkillBonus(uint8_t skill) {
    int bonus = 0;
    for (uint8_t index = 0; index < itemCount; ++index) {
        if (items[index].isSpell && game.owned[index] > 0) {
            bonus += items[index].skillBonus[skill];
        }
    }
    return bonus;
}

int playerSkill(uint8_t skill) {
    return game.skills[skill] + spellSkillBonus(skill);
}

// Writes a skill as "+1", or "+1 (+5 spell)" when a spell adds to it.
void formatSkill(char *text, size_t capacity, uint8_t skill) {
    int value = game.skills[skill];
    int length = snprintf(text, capacity, value == 0 ? "%d" : "%+d", value);
    int bonus = spellSkillBonus(skill);
    if (bonus != 0) {
        snprintf(text + length, capacity - length, " (%+d spell)", bonus);
    }
}

// Call after loadItems(), because drops are looked up in the item list.
void loadMonsters() {
    const char *cursor = monstersCsvStart;
    monsterCount = 0;
    readCsvRow(cursor, monstersCsvEnd, csvRow);  // header
    while (readCsvRow(cursor, monstersCsvEnd, csvRow)) {
        if (csvRow.fields[0][0] == '\0') {
            continue;
        }
        if (monsterCount == MAX_MONSTERS) {
            Serial.println("CSV: too many monsters, raise MAX_MONSTERS");
            break;
        }
        // Name, Attack, Damage, Armor, HP, Drops, Gold, XP, Notes, Frequency
        Monster &monster = monsters[monsterCount++];
        memset(&monster, 0, sizeof(monster));
        snprintf(monster.name, sizeof(monster.name), "%s", csvRow.fields[0]);
        monster.attack = constrain(atoi(csvRow.fields[1]), -99, 99);
        parseDamage(csvRow.fields[2], monster.dieSides, monster.damageBonus);
        monster.armor = std::min<uint32_t>(255, parseNumber(csvRow.fields[3]));
        monster.hp = constrain(parseNumber(csvRow.fields[4]), 1, 255);
        monster.gold = parseNumber(csvRow.fields[6]);
        monster.xp = std::min(MAX_XP, parseNumber(csvRow.fields[7]));
        monster.frequency =
            std::min<uint32_t>(1000, parseNumber(csvRow.fields[9]));

        // Notes are ignored unless they name a poison spell
        monster.poisonSpell = findItem(csvRow.fields[8]);
        if (monster.poisonSpell != NO_ITEM &&
            items[monster.poisonSpell].poisonDamage == 0) {
            monster.poisonSpell = NO_ITEM;
        }

        char *position = nullptr;
        for (char *name = strtok_r(csvRow.fields[5], ",", &position);
            name != nullptr; name = strtok_r(nullptr, ",", &position)) {
            name = trimText(name);
            uint8_t item = findItem(name);
            if (item == NO_ITEM || items[item].isSpell) {
                Serial.printf("CSV: %s drops unknown item %s\n",
                    monster.name, name);
            } else if (monster.dropCount < MAX_DROPS) {
                monster.drops[monster.dropCount++] = item;
            }
        }
    }
}

void drawCenteredText(const char *text, int y, uint8_t textSize,
    uint16_t color) {
    tft.setTextSize(textSize);
    tft.setTextColor(color);
    int textWidth = static_cast<int>(strlen(text)) * 6 * textSize;
    int x = std::max(0, (SCREEN_WIDTH - textWidth) / 2);
    tft.setCursor(x, y);
    tft.print(text);
}

void drawTextCenteredInCell(const char *text, int left, int width, int y,
    uint8_t textSize, uint16_t color) {
    tft.setTextSize(textSize);
    tft.setTextColor(color);
    int textWidth = static_cast<int>(strlen(text)) * 6 * textSize;
    tft.setCursor(left + (width - textWidth) / 2, y);
    tft.print(text);
}

uint32_t randomBelow(uint32_t upperExclusive) {
    uint32_t threshold = (0U - upperExclusive) % upperExclusive;
    uint32_t value;
    do {
        value = esp_random();
    } while (value < threshold);
    return value % upperExclusive;
}

// ---------------------------------------------------------------------------
// Images: GIF and PNG files in IMAGE_DIRECTORY on the SD card. An image is
// never scaled, so it has to fit in an IMAGE_SIZE x IMAGE_SIZE box.
//
//   rat.png         the still image, used whenever the rat does not move
//   rat.gif         waiting, can be played as a loop
//   rat_attack.gif  the rat attacks; optional, without it rat.gif is used
//   rat_dies.gif    the rat is defeated
//   rat_wins.gif    the rat wins
//
// A number at the end (rat_dies2.gif) adds another version, and one of the
// versions is picked at random. They all share the one still image. A space in
// a name is written as _ (cave_spider.gif).
//
// background1.png, background2.png and so on are shown behind the battles, one
// picked at random for each battle. They are BACKGROUND_WIDTH x
// BACKGROUND_HEIGHT and start at the top of the screen.
// ---------------------------------------------------------------------------

enum class Action : uint8_t { Default, Dies, Wins, Attack };
const uint8_t ACTION_COUNT = 4;
const char *const ACTION_SUFFIXES[ACTION_COUNT] = {
    "", "_dies", "_wins", "_attack"};

struct ImageFile {
    std::string name;  // empty if there is no usable file
    bool found;        // on the card, usable or not
    uint16_t width;
    uint16_t height;
};

// A GIF, and a PNG with the same name if there is one
struct ImageVersion {
    uint16_t number;  // 0 = no number in the name, otherwise the number + 1
    ImageFile gif;
    ImageFile png;
    uint8_t gifFailures;
};

struct Actor {
    char imageName[NAME_BUFFER_SIZE];  // the name with _ for each space
    std::vector<ImageVersion> versions[ACTION_COUNT];
};

struct ImageBox {  // top left corner of an IMAGE_SIZE x IMAGE_SIZE area
    int x;
    int y;
};

struct Playback {
    bool active;       // an animation, or a still in place of one
    bool gifOpen;
    bool atLastFrame;
    bool loop;
    bool finished;     // played through once
    uint8_t actor;
    Action action;
    uint8_t version;
    ImageBox box;
    uint32_t nextFrameAt;
};

Actor actors[MAX_CHARACTERS + MAX_MONSTERS];  // the characters come first
uint8_t actorCount = 0;
std::vector<std::string> imageProblems;
Playback playback = {};

PNG pngDecoder;
File pngFile;
AnimatedGIF gifDecoder;
File gifFile;
uint16_t pngLine[BACKGROUND_WIDTH];
uint16_t *imageCanvas = nullptr;  // one box, allocated once at startup
ImageBox canvasBox = {};          // where the canvas goes on the screen
int imageLeft = 0;                // where the image is inside the box
int imageTop = 0;
bool gifFrameStarting = false;
struct {
    int x;
    int y;
    int width;
    int height;
} gifClearArea = {};  // to be cleared before the next frame

// The background of the current battle is kept in memory, so anything in front
// of it can be redrawn without reading the card. It is split up because no
// single block of free memory is large enough. About half of it goes in memory
// that only works with aligned 32-bit reads and writes (IRAM), which nothing
// else can use. Do not use the strips directly: call readBackgroundRow() and
// writeBackgroundRow().
std::vector<ImageFile> backgrounds;
volatile uint32_t *backgroundStrips[BACKGROUND_STRIPS] = {};
bool backgroundLoaded = false;

uint8_t monsterActor(uint8_t monsterIndex) {
    return characterCount + monsterIndex;
}

// Expects the SPI bus to be on the SD card.
void closeGif() {
    if (playback.gifOpen) {
        gifDecoder.close();
        playback.gifOpen = false;
    }
}

// Runs an action that uses the SD card. If it fails, the card is mounted again
// and the action gets one more try, because the card may have been swapped.
// The card shares its SPI bus with the touchscreen, so touch is off meanwhile.
template <typename CardAction>
bool withSdCard(CardAction action) {
    for (uint8_t attempt = 0; attempt < 2; ++attempt) {
        if (!sdCardMounted) {
            closeGif();
            SD.end();
            initSdCard();
            if (!sdCardMounted) {
                break;
            }
        }
        bool done = selectSdBus() && action();
        selectTouchBus();
        if (done) {
            return true;
        }
        sdCardMounted = false;
    }
    selectTouchBus();
    return false;
}

void *pngOpen(const char *filename, int32_t *size) {
    pngFile = SD.open(filename, FILE_READ);
    if (!pngFile) {
        *size = 0;
        return nullptr;
    }
    *size = static_cast<int32_t>(pngFile.size());
    return &pngFile;
}

void imageClose(void *handle) {
    File *file = static_cast<File *>(handle);
    if (file != nullptr && *file) {
        file->close();
    }
}

int32_t pngRead(PNGFILE *file, uint8_t *buffer, int32_t length) {
    File *source = static_cast<File *>(file->fHandle);
    return source != nullptr && *source ? source->read(buffer, length) : 0;
}

int32_t pngSeek(PNGFILE *file, int32_t position) {
    File *source = static_cast<File *>(file->fHandle);
    if (source == nullptr || !*source || position < 0) {
        return 0;
    }
    return source->seek(static_cast<uint32_t>(position)) ? 1 : 0;
}

// Two pixels are kept in each 32-bit word.
volatile uint32_t *backgroundRow(int y) {
    return backgroundStrips[y / BACKGROUND_STRIP_ROWS] +
        y % BACKGROUND_STRIP_ROWS * (BACKGROUND_WIDTH / 2);
}

void writeBackgroundRow(int y, const uint16_t *pixels) {
    volatile uint32_t *row = backgroundRow(y);
    for (int x = 0; x < BACKGROUND_WIDTH; x += 2) {
        row[x / 2] = pixels[x] | static_cast<uint32_t>(pixels[x + 1]) << 16;
    }
}

void readBackgroundRow(int x, int y, int width, uint16_t *pixels) {
    const volatile uint32_t *row = backgroundRow(y);
    for (int end = x + width; x < end; ++x) {
        uint32_t pair = row[x / 2];
        *pixels++ = x % 2 == 0 ? pair & 0xFFFF : pair >> 16;
    }
}

// The background is used by the battle screen only.
bool backgroundVisible() {
    return backgroundLoaded && game.screen == Screen::Combat;
}

// Fills part of the canvas with what is behind the image.
void clearCanvasArea(int x, int y, int width, int height) {
    for (int row = y; row < y + height; ++row) {
        uint16_t *destination = imageCanvas + row * IMAGE_SIZE + x;
        if (backgroundVisible() && canvasBox.y + row < BACKGROUND_HEIGHT) {
            readBackgroundRow(canvasBox.x + x, canvasBox.y + row, width,
                destination);
        } else {
            std::fill_n(destination, width, SCREEN_BACKGROUND);
        }
    }
}

int pngDraw(PNGDRAW *draw) {
    int row = imageTop + draw->y;
    if (row < 0 || row >= IMAGE_SIZE || imageLeft + draw->iWidth > IMAGE_SIZE) {
        return 0;
    }
    pngDecoder.getLineAsRGB565(draw, pngLine, PNG_RGB565_LITTLE_ENDIAN,
        SCREEN_BACKGROUND_RGB);
    uint16_t *destination = imageCanvas + row * IMAGE_SIZE + imageLeft;
    if (!draw->iHasAlpha) {
        std::copy_n(pngLine, draw->iWidth, destination);
        return 1;
    }
    // Leave out the transparent pixels
    uint8_t mask[(IMAGE_SIZE + 7) / 8] = {};
    pngDecoder.getAlphaMask(draw, mask, 128);
    for (int x = 0; x < draw->iWidth; ++x) {
        if (mask[x / 8] & (0x80 >> (x % 8))) {
            destination[x] = pngLine[x];
        }
    }
    return 1;
}

int backgroundDraw(PNGDRAW *draw) {
    if (draw->y < 0 || draw->y >= BACKGROUND_HEIGHT ||
        draw->iWidth != BACKGROUND_WIDTH) {
        return 0;
    }
    pngDecoder.getLineAsRGB565(draw, pngLine, PNG_RGB565_LITTLE_ENDIAN,
        SCREEN_BACKGROUND_RGB);
    writeBackgroundRow(draw->y, pngLine);
    return 1;
}

void *gifOpen(const char *filename, int32_t *size) {
    gifFile = SD.open(filename, FILE_READ);
    if (!gifFile) {
        *size = 0;
        return nullptr;
    }
    *size = static_cast<int32_t>(gifFile.size());
    return &gifFile;
}

int32_t gifRead(GIFFILE *file, uint8_t *buffer, int32_t length) {
    File *source = static_cast<File *>(file->fHandle);
    if (source == nullptr || !*source || length <= 0) {
        return 0;
    }
    int32_t remaining = file->iSize - file->iPos;
    if (remaining <= 0) {
        return 0;
    }
    int32_t bytesToRead = length;
    if (remaining < bytesToRead) {
        bytesToRead = remaining - 1;
    }
    if (bytesToRead <= 0) {
        return 0;
    }
    int32_t bytesRead = static_cast<int32_t>(source->read(
        buffer, static_cast<size_t>(bytesToRead)));
    file->iPos = static_cast<int32_t>(source->position());
    return bytesRead;
}

int32_t gifSeek(GIFFILE *file, int32_t position) {
    File *source = static_cast<File *>(file->fHandle);
    if (source == nullptr || !*source || position < 0 ||
        !source->seek(static_cast<uint32_t>(position))) {
        return -1;
    }
    file->iPos = static_cast<int32_t>(source->position());
    return file->iPos;
}

// Draws one line of a frame, leaving out its transparent pixels.
void gifDraw(GIFDRAW *draw) {
    int left = imageLeft + draw->iX;
    int top = imageTop + draw->iY;
    int width = std::min<int>(draw->iWidth, IMAGE_SIZE - left);

    if (gifFrameStarting) {
        // Remove the previous frame if it asked for that
        clearCanvasArea(gifClearArea.x, gifClearArea.y, gifClearArea.width,
            gifClearArea.height);
        gifClearArea = {};
        if (draw->ucDisposalMethod >= 2 && width > 0 && top < IMAGE_SIZE) {
            gifClearArea = {left, top, width,
                std::min<int>(draw->iHeight, IMAGE_SIZE - top)};
        }
        gifFrameStarting = false;
    }

    int row = top + draw->y;
    if (row >= IMAGE_SIZE) {
        return;
    }
    uint16_t *destination = imageCanvas + row * IMAGE_SIZE + left;
    for (int x = 0; x < width; ++x) {
        uint8_t pixel = draw->pPixels[x];
        if (!draw->ucHasTransparency || pixel != draw->ucTransparent) {
            destination[x] = draw->pPalette[pixel];
        }
    }
}

void clearImageCanvas() {
    clearCanvasArea(0, 0, IMAGE_SIZE, IMAGE_SIZE);
    gifClearArea = {};
}

// Smaller images stand in the middle of the bottom edge of the box.
void placeImage(const ImageFile &image, const ImageBox &box) {
    canvasBox = box;
    imageLeft = (IMAGE_SIZE - image.width) / 2;
    imageTop = IMAGE_SIZE - image.height;
    clearImageCanvas();
}

void pushImageCanvas() {
    tft.drawRGBBitmap(canvasBox.x, canvasBox.y, imageCanvas, IMAGE_SIZE,
        IMAGE_SIZE);
}

std::string imagePath(const ImageFile &image) {
    return std::string(IMAGE_DIRECTORY) + "/" + image.name;
}

// Expects the SPI bus to be on the SD card.
bool drawPng(const ImageFile &image, const ImageBox &box) {
    if (image.name.empty() || imageCanvas == nullptr) {
        return false;
    }
    std::string path = imagePath(image);
    if (pngDecoder.open(path.c_str(), pngOpen, imageClose, pngRead, pngSeek,
            pngDraw) != PNG_SUCCESS) {
        imageClose(&pngFile);
        return false;
    }
    bool drawn = false;
    if (pngDecoder.getWidth() == image.width &&
        pngDecoder.getHeight() == image.height) {
        placeImage(image, box);
        drawn = pngDecoder.decode(nullptr, 0) == PNG_SUCCESS;
    }
    pngDecoder.close();
    if (drawn) {
        pushImageCanvas();
    }
    return drawn;
}

// Expects the SPI bus to be on the SD card.
bool drawNextGifFrame() {
    gifFrameStarting = true;
    int frameDelay = 0;
    int result = gifDecoder.playFrame(false, &frameDelay);
    int error = gifDecoder.getLastError();
    // Data after the last frame is reported as an empty frame, not a failure
    if (result < 0 || (error != GIF_SUCCESS && error != GIF_EMPTY_FRAME)) {
        return false;
    }
    if (error == GIF_SUCCESS) {
        pushImageCanvas();
    }
    playback.atLastFrame = result == 0;

    // Keep a steady rate, unless reading the card cannot keep up
    playback.nextFrameAt += error != GIF_SUCCESS ? 0
        : frameDelay > 0 ? frameDelay : DEFAULT_FRAME_MS;
    if (static_cast<int32_t>(millis() - playback.nextFrameAt) > 0) {
        playback.nextFrameAt = millis();
    }
    return true;
}

// Opens a GIF and draws its first frame. Expects the bus to be on the SD card.
bool startGif(const ImageFile &image) {
    if (image.name.empty() || imageCanvas == nullptr) {
        return false;
    }
    std::string path = imagePath(image);
    if (!gifDecoder.open(path.c_str(), gifOpen, imageClose, gifRead, gifSeek,
            gifDraw)) {
        imageClose(&gifFile);
        return false;
    }
    playback.gifOpen = true;
    placeImage(image, playback.box);
    playback.nextFrameAt = millis();
    if (gifDecoder.getCanvasWidth() != image.width ||
        gifDecoder.getCanvasHeight() != image.height || !drawNextGifFrame()) {
        closeGif();
        return false;
    }
    return true;
}

// Expects the SPI bus to be on the SD card.
bool readBackground(const ImageFile &image) {
    if (pngDecoder.open(imagePath(image).c_str(), pngOpen, imageClose, pngRead,
            pngSeek, backgroundDraw) != PNG_SUCCESS) {
        imageClose(&pngFile);
        return false;
    }
    bool done = pngDecoder.getWidth() == BACKGROUND_WIDTH &&
        pngDecoder.getHeight() == BACKGROUND_HEIGHT &&
        pngDecoder.decode(nullptr, 0) == PNG_SUCCESS;
    pngDecoder.close();
    return done;
}

// Picks the background for a new battle. If it cannot be read, the battle has
// a plain background.
void chooseBackground() {
    backgroundLoaded = false;
    if (backgrounds.empty() || backgroundStrips[0] == nullptr) {
        return;
    }
    const ImageFile &image = backgrounds[randomBelow(backgrounds.size())];
    backgroundLoaded = withSdCard([&]() { return readBackground(image); });
    if (!backgroundLoaded) {
        Serial.printf("Images: cannot show %s\n", image.name.c_str());
    }
}

// Reserves the memory for the background, all of it or nothing. Call this after
// the SD card was mounted, because that needs a large block of memory as well.
void allocateBackground() {
    bool enough = true;
    for (volatile uint32_t *&strip : backgroundStrips) {
        strip = static_cast<uint32_t *>(heap_caps_malloc(
            BACKGROUND_WIDTH * BACKGROUND_STRIP_ROWS * sizeof(uint16_t),
            MALLOC_CAP_32BIT));  // takes IRAM first
        enough = enough && strip != nullptr;
    }
    // ESP.getFreeHeap() would count the IRAM too
    if (!enough || heap_caps_get_free_size(MALLOC_CAP_8BIT) < MIN_FREE_HEAP) {
        for (volatile uint32_t *&strip : backgroundStrips) {
            heap_caps_free(const_cast<uint32_t *>(strip));
            strip = nullptr;
        }
    }
    Serial.printf("Images: background %s, %lu bytes free, largest block %lu\n",
        backgroundStrips[0] == nullptr ? "does not fit" : "fits",
        static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
        static_cast<unsigned long>(
            heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
}

// Clears part of the battle screen, which shows the background again.
void clearCombatArea(int x, int y, int width, int height) {
    if (backgroundVisible() && y < BACKGROUND_HEIGHT) {
        int rows = std::min(height, BACKGROUND_HEIGHT - y);
        tft.startWrite();
        tft.setAddrWindow(x, y, width, rows);
        for (int row = y; row < y + rows; ++row) {
            readBackgroundRow(x, row, width, pngLine);
            tft.writePixels(pngLine, width);
        }
        tft.endWrite();
        y += rows;
        height -= rows;
    }
    if (height > 0) {
        tft.fillRect(x, y, width, height, SCREEN_BACKGROUND);
    }
}

void drawImagePlaceholder(const ImageBox &box) {
    tft.fillRect(box.x, box.y, IMAGE_SIZE, IMAGE_SIZE, SCREEN_BACKGROUND);
    tft.drawRect(box.x, box.y, IMAGE_SIZE, IMAGE_SIZE, DISABLED_GREY);
    drawTextCenteredInCell("no image", box.x, IMAGE_SIZE, box.y + 46, 1,
        ILI9341_WHITE);
}

// True if at least one PNG was found, so it is worth reading the card.
bool hasStill(uint8_t actor, Action action) {
    for (const ImageVersion &version :
        actors[actor].versions[static_cast<uint8_t>(action)]) {
        if (!version.png.name.empty()) {
            return true;
        }
    }
    return false;
}

// Draws a version's PNG if it has one, otherwise the still that they share.
// Expects the SPI bus to be on the SD card.
bool drawStillFromCard(uint8_t actor, Action action, uint8_t version,
    const ImageBox &box) {
    const std::vector<ImageVersion> &versions =
        actors[actor].versions[static_cast<uint8_t>(action)];
    if (version < versions.size() && drawPng(versions[version].png, box)) {
        return true;
    }
    for (size_t other = 0; other < versions.size(); ++other) {
        if (other != version && drawPng(versions[other].png, box)) {
            return true;
        }
    }
    return action != Action::Default &&
        drawStillFromCard(actor, Action::Default, 0, box);
}

// Draws a still image. Stop the animation first: they share the canvas.
void drawStill(uint8_t actor, Action action, uint8_t version,
    const ImageBox &box) {
    bool available = hasStill(actor, action) ||
        hasStill(actor, Action::Default);
    if (!available || !withSdCard([&]() {
            return drawStillFromCard(actor, action, version, box);
        })) {
        drawImagePlaceholder(box);
    }
}

void stopAnimation() {
    if (playback.gifOpen) {
        selectSdBus();
        closeGif();
        selectTouchBus();
    }
    playback.active = false;
}

// The attack animation if there is one that works, otherwise the default one.
Action attackAction(uint8_t actor) {
    for (const ImageVersion &version :
        actors[actor].versions[static_cast<uint8_t>(Action::Attack)]) {
        if (!version.gif.name.empty() &&
            version.gifFailures < MAX_GIF_FAILURES) {
            return Action::Attack;
        }
    }
    return Action::Default;
}

// Picks one of the versions that have a working GIF, or the first one.
uint8_t chooseVersion(uint8_t actor, Action action) {
    const std::vector<ImageVersion> &versions =
        actors[actor].versions[static_cast<uint8_t>(action)];
    uint8_t choice = 0;
    uint8_t usable = 0;
    for (uint8_t version = 0; version < versions.size(); ++version) {
        if (!versions[version].gif.name.empty() &&
            versions[version].gifFailures < MAX_GIF_FAILURES &&
            (++usable == 1 || randomBelow(usable) == 0)) {
            choice = version;
        }
    }
    return choice;
}

// Plays an animation once or as a loop. Without a working GIF, the still image
// takes its place for STILL_ACTION_MS.
void playAnimation(uint8_t actor, Action action, const ImageBox &box,
    bool loop) {
    stopAnimation();
    playback.active = true;
    playback.atLastFrame = false;
    playback.finished = false;
    playback.loop = loop;
    playback.actor = actor;
    playback.action = action;
    playback.version = chooseVersion(actor, action);
    playback.box = box;

    std::vector<ImageVersion> &versions =
        actors[actor].versions[static_cast<uint8_t>(action)];
    if (playback.version < versions.size()) {
        ImageVersion &version = versions[playback.version];
        if (!version.gif.name.empty() &&
            version.gifFailures < MAX_GIF_FAILURES) {
            if (withSdCard([&]() { return startGif(version.gif); })) {
                return;
            }
            if (sdCardMounted || withSdCard([]() {
                    return SD.exists(IMAGE_DIRECTORY);
                })) {
                ++version.gifFailures;  // the file is bad, not the card
            }
            Serial.printf("Images: cannot play %s\n",
                version.gif.name.c_str());
        }
    }
    drawStill(actor, action, playback.version, box);
    playback.nextFrameAt = millis() + STILL_ACTION_MS;
}

// Shows the next frame when it is due.
void updateAnimation() {
    if (!playback.active ||
        static_cast<int32_t>(millis() - playback.nextFrameAt) < 0) {
        return;
    }
    if (!playback.gifOpen) {
        playback.finished = true;
        return;
    }
    if (playback.atLastFrame) {  // it has been shown for its full time
        playback.finished = true;
        if (!playback.loop) {
            return;
        }
        if (actors[playback.actor].versions[
                static_cast<uint8_t>(playback.action)].size() > 1) {
            playAnimation(playback.actor, playback.action, playback.box, true);
            return;
        }
    }
    selectSdBus();
    if (playback.atLastFrame) {
        gifDecoder.reset();
        clearImageCanvas();
    }
    bool drawn = drawNextGifFrame();
    if (!drawn) {
        closeGif();
    }
    selectTouchBus();
    if (!drawn) {
        actors[playback.actor].versions[static_cast<uint8_t>(playback.action)]
            [playback.version].gifFailures++;
        drawStill(playback.actor, playback.action, playback.version,
            playback.box);
        playback.nextFrameAt = millis() + STILL_ACTION_MS;
    }
}

// Runs quickly through what is left of an animation, so that its last frame
// stays on the screen.
void skipToLastFrame() {
    if (!playback.active || !playback.gifOpen || playback.atLastFrame) {
        return;
    }
    selectSdBus();
    while (!playback.atLastFrame && drawNextGifFrame()) {
    }
    selectTouchBus();
}

bool hasExtension(const char *name, const char *extension) {
    const char *dot = strrchr(name, '.');
    return dot != nullptr && strcasecmp(dot, extension) == 0;
}

// Matches a name without its extension, such as Cave_Spider_dies2.
bool matchImageName(const char *name, const char *imageName, uint8_t &action,
    uint16_t &number) {
    size_t length = strlen(imageName);
    if (length == 0 || strncasecmp(name, imageName, length) != 0) {
        return false;
    }
    name += length;
    action = 0;
    for (uint8_t index = 1; index < ACTION_COUNT; ++index) {
        size_t suffixLength = strlen(ACTION_SUFFIXES[index]);
        if (strncasecmp(name, ACTION_SUFFIXES[index], suffixLength) == 0) {
            action = index;
            name += suffixLength;
            break;
        }
    }
    number = 0;
    if (*name == '\0') {
        return true;
    }
    if (strlen(name) > 3 || strspn(name, "0123456789") != strlen(name)) {
        return false;
    }
    number = atoi(name) + 1;
    return true;
}

// Reads the size of a GIF or PNG and looks for problems. Returns false if the
// image cannot be used.
bool checkImageFile(File &file, ImageFile &image, bool isGif,
    bool isBackground) {
    const char *name = image.name.c_str();
    char text[96];
    uint8_t header[29] = {};
    uint8_t ending[8] = {};
    size_t size = file.size();
    bool readable = size > sizeof(header) &&
        static_cast<size_t>(file.read(header, sizeof(header))) ==
            sizeof(header) &&
        file.seek(size - sizeof(ending)) &&
        static_cast<size_t>(file.read(ending, sizeof(ending))) ==
            sizeof(ending);
    if (!readable || (isGif ? memcmp(header, "GIF8", 4) != 0
            : memcmp(header, "\x89PNG\r\n\x1a\n", 8) != 0 ||
                memcmp(header + 12, "IHDR", 4) != 0)) {
        snprintf(text, sizeof(text), "Not a %s image: %s",
            isGif ? "GIF" : "PNG", name);
        imageProblems.push_back(text);
        return false;
    }

    uint32_t width = 0;
    uint32_t height = 0;
    if (isGif) {
        width = header[6] | header[7] << 8;
        height = header[8] | header[9] << 8;
    } else {
        for (uint8_t index = 0; index < 4; ++index) {
            width = width << 8 | header[16 + index];
            height = height << 8 | header[20 + index];
        }
    }
    if (isBackground) {
        if (width != BACKGROUND_WIDTH || height != BACKGROUND_HEIGHT) {
            snprintf(text, sizeof(text), "Not %dx%d: %s", BACKGROUND_WIDTH,
                BACKGROUND_HEIGHT, name);
            imageProblems.push_back(text);
            return false;
        }
    } else if (width > IMAGE_SIZE || height > IMAGE_SIZE ||
        width < MIN_IMAGE_SIZE || height < MIN_IMAGE_SIZE) {
        snprintf(text, sizeof(text), "%s, %lux%lu: %s",
            width > IMAGE_SIZE || height > IMAGE_SIZE
                ? "Too large" : "Too small",
            static_cast<unsigned long>(width),
            static_cast<unsigned long>(height), name);
        imageProblems.push_back(text);
        return false;
    }
    if (!isGif && (header[24] > 8 || header[28] != 0)) {
        snprintf(text, sizeof(text), "%s PNG not supported: %s",
            header[24] > 8 ? "16-bit" : "Interlaced", name);
        imageProblems.push_back(text);
        return false;
    }
    // A file that was not copied completely has no end marker. It may still
    // work in part, so it is only reported.
    if (isGif ? ending[7] != 0x3B : memcmp(ending, "IEND", 4) != 0) {
        snprintf(text, sizeof(text), "Incomplete file: %s", name);
        imageProblems.push_back(text);
    }
    image.width = width;
    image.height = height;
    return true;
}

// Adds a file to the backgrounds, or to the character or monster it belongs to.
void addImageFile(File &file, const char *name) {
    bool isGif = hasExtension(name, ".gif");
    std::string stem(name, strrchr(name, '.') - name);
    uint8_t backgroundAction = 0;
    uint16_t backgroundNumber = 0;
    if (hasExtension(name, ".png") && matchImageName(stem.c_str(),
            BACKGROUND_NAME, backgroundAction, backgroundNumber) &&
        backgroundAction == 0) {
        ImageFile image = {};
        image.found = true;
        image.name = name;
        if (checkImageFile(file, image, false, true)) {
            backgrounds.push_back(image);
        }
        return;
    }
    for (uint8_t index = 0; index < actorCount &&
        (isGif || hasExtension(name, ".png")); ++index) {
        uint8_t action = 0;
        uint16_t number = 0;
        if (!matchImageName(stem.c_str(), actors[index].imageName, action,
                number)) {
            continue;
        }
        std::vector<ImageVersion> &versions = actors[index].versions[action];
        size_t position = 0;
        while (position < versions.size() &&
            versions[position].number < number) {
            ++position;
        }
        if (position == versions.size() ||
            versions[position].number != number) {
            ImageVersion version = {};
            version.number = number;
            versions.insert(versions.begin() + position, version);
        }
        ImageFile &image =
            isGif ? versions[position].gif : versions[position].png;
        image.found = true;
        image.name = name;
        if (!checkImageFile(file, image, isGif, false)) {
            image.name.clear();
        }
        return;
    }
    imageProblems.push_back(std::string("Not used: ") + name);
}

// Expects the SPI bus to be on the SD card.
bool scanImageDirectory() {
    imageProblems.clear();
    backgrounds.clear();
    for (uint8_t index = 0; index < actorCount; ++index) {
        for (std::vector<ImageVersion> &versions : actors[index].versions) {
            versions.clear();
        }
    }
    File directory = SD.open(IMAGE_DIRECTORY);
    if (!directory) {
        return false;
    }
    for (File file = directory.openNextFile(); file;
        file = directory.openNextFile()) {
        const char *slash = strrchr(file.name(), '/');
        const char *name = slash == nullptr ? file.name() : slash + 1;
        if (!file.isDirectory() && name[0] != '.' &&
            (hasExtension(name, ".gif") || hasExtension(name, ".png") ||
                hasExtension(name, ".jpg") || hasExtension(name, ".jpeg") ||
                hasExtension(name, ".bmp"))) {
            addImageFile(file, name);
        }
        file.close();
    }
    directory.close();
    return true;
}

// Reports the files that should exist but do not, and GIFs that do not have
// the same size as their PNG. Only the still image has to be a PNG.
void checkExpectedImages() {
    std::vector<std::string> missing;
    if (backgrounds.empty()) {
        missing.push_back(std::string("Missing: ") + BACKGROUND_NAME +
            "1.png");
    }
    char text[96];
    for (uint8_t index = 0; index < actorCount; ++index) {
        for (uint8_t action = 0; action < ACTION_COUNT; ++action) {
            std::string base = std::string(actors[index].imageName) +
                ACTION_SUFFIXES[action];
            std::vector<ImageVersion> &versions =
                actors[index].versions[action];
            bool optional = static_cast<Action>(action) == Action::Attack;
            if (!optional &&
                (versions.empty() || versions[0].number != 0)) {
                missing.push_back("Missing: " + base + ".gif");
                if (action == 0) {
                    missing.push_back("Missing: " + base + ".png");
                }
            }
            for (const ImageVersion &version : versions) {
                std::string name = base;
                if (version.number > 0) {
                    snprintf(text, sizeof(text), "%u",
                        static_cast<unsigned>(version.number - 1));
                    name += text;
                }
                if (!version.gif.found) {
                    missing.push_back("Missing: " + name + ".gif");
                }
                if (!version.png.found && action == 0 && version.number == 0) {
                    missing.push_back("Missing: " + name + ".png");
                }
                if (!version.gif.name.empty() && !version.png.name.empty() &&
                    (version.gif.width != version.png.width ||
                        version.gif.height != version.png.height)) {
                    imageProblems.push_back("GIF and PNG sizes differ: " +
                        name);
                }
            }
        }
    }
    imageProblems.insert(imageProblems.begin(), missing.begin(),
        missing.end());
}

void setActorName(uint8_t index, const char *name) {
    snprintf(actors[index].imageName, sizeof(actors[index].imageName), "%s",
        name);
    std::replace(actors[index].imageName,
        actors[index].imageName + strlen(actors[index].imageName), ' ', '_');
}

// Finds the images of every character and monster and lists the problems in
// imageProblems. Call after loadCharacters() and loadMonsters().
void findImages() {
    actorCount = characterCount + monsterCount;
    for (uint8_t index = 0; index < characterCount; ++index) {
        setActorName(index, characters[index].name);
    }
    for (uint8_t index = 0; index < monsterCount; ++index) {
        setActorName(monsterActor(index), monsters[index].name);
    }
    if (withSdCard(scanImageDirectory)) {
        if (!backgrounds.empty()) {
            allocateBackground();
            if (backgroundStrips[0] == nullptr) {
                imageProblems.push_back(
                    "Not enough memory to show backgrounds");
            }
        }
        checkExpectedImages();
    } else {
        // Do not list every single file
        initSdCard();
        imageProblems.assign(1, sdCardMounted
            ? std::string("No folder ") + IMAGE_DIRECTORY + " on the SD card"
            : std::string("SD card not available"));
    }
    if (imageCanvas == nullptr) {
        imageProblems.push_back("Not enough memory to show images");
    }
    for (const std::string &problem : imageProblems) {
        Serial.printf("Images: %s\n", problem.c_str());
    }
}

void drawButton(const Button &button, const char *label, uint16_t fillColor,
    uint16_t textColor) {
    tft.fillRect(button.x, button.y, button.width, button.height, fillColor);
    tft.drawRect(button.x, button.y, button.width, button.height, textColor);
    drawTextCenteredInCell(label, button.x, button.width,
        button.y + (button.height - 8) / 2, 1, textColor);
}

// EXPLORE and SHOP get narrower to make room for SPECIAL SHOP.
Button exploreButton() {
    Button button = {8, 176, specialStoreUnlocked() ? 96 : 148, 28};
    return button;
}

Button shopButton() {
    Button button = {164, 176, 148, 28};
    if (specialStoreUnlocked()) {
        button.x = 112;
        button.width = 96;
    }
    return button;
}

const Button SPECIAL_SHOP_BUTTON = {216, 176, 96, 28};  // once unlocked

Button profileButton() {
    Button button = {8, 208, 96, 28};
    return button;
}

Button trainingButton() {
    Button button = {112, 208, 96, 28};
    return button;
}

const Button SAVE_BUTTON = {216, 208, 96, 28};
const Button LOAD_GAME_BUTTON = {196, 206, 116, 30};

const Button ATTACK_BUTTON = {6, 160, 100, 34};
const Button WEAPON_BUTTON = {110, 160, 100, 34};
const Button POTION_BUTTON = {214, 160, 100, 34};
const Button CAST_BUTTON = {110, 200, 100, 34};  // spell casters only

// ROB and RUN move apart to make room for CAST SPELL.
Button robButton() {
    int x = playerCastsSpells() ? 6 : 58;
    Button button = {x, 200, 100, 34};
    return button;
}

Button runButton() {
    int x = playerCastsSpells() ? 214 : 162;
    Button button = {x, 200, 100, 34};
    return button;
}

Button playAgainButton() {
    Button button = {80, 192, 160, 34};
    return button;
}

bool pointInButton(int x, int y, const Button &button) {
    return x >= button.x && x < button.x + button.width &&
        y >= button.y && y < button.y + button.height;
}

void drawCharacterSelectionScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("CHOOSE A CHARACTER", 8, 2, ILI9341_WHITE);

    if (characterCount == 0) {
        drawCenteredText("NO PLAYABLE CHARACTERS", 100, 1, ILI9341_RED);
        return;
    }

    int cellWidth = SCREEN_WIDTH / characterCount;
    for (uint8_t slot = 0; slot < characterCount; ++slot) {
        int cellLeft = slot * cellWidth;
        int cellRight = (slot + 1) * cellWidth;
        int actualWidth = cellRight - cellLeft;
        int cardLeft = cellLeft + 1;
        int cardWidth = actualWidth - 2;
        tft.drawRect(cardLeft, 30, cardWidth, 171, ACCENT_CYAN);
        ImageBox box = {cardLeft + (cardWidth - IMAGE_SIZE) / 2, 44};
        drawStill(slot, Action::Default, 0, box);
        drawTextCenteredInCell(characters[slot].name, cardLeft, cardWidth, 157, 1,
            ILI9341_WHITE);

        char hpText[12];
        snprintf(hpText, sizeof(hpText), "%u HP",
            static_cast<unsigned>(characters[slot].startingHp));
        drawTextCenteredInCell(hpText, cardLeft, cardWidth, 174, 1,
            ILI9341_WHITE);
    }
    drawTextCenteredInCell("Tap a character to begin", 8, 180, 218, 1,
        ILI9341_WHITE);
    drawButton(LOAD_GAME_BUTTON, "LOAD GAME", PLAYER_GREEN, ILI9341_BLACK);
}

const ImageBox EXPLORE_IMAGE = {110, 34};

void drawExploreScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("EXPLORE / SHOP", 6, 2, ILI9341_WHITE);
    tft.drawRect(76, 27, 168, 144, ACCENT_CYAN);
    drawTextCenteredInCell(game.characterName, 76, 168, 141, 2,
        ILI9341_WHITE);

    char hpText[32];
    snprintf(hpText, sizeof(hpText), "HP %u / %u   Gold %lu",
        static_cast<unsigned>(game.playerHp),
        static_cast<unsigned>(game.playerStartingHp),
        static_cast<unsigned long>(game.gold));
    drawTextCenteredInCell(hpText, 76, 168, 160, 1, ILI9341_WHITE);

    drawButton(exploreButton(), "EXPLORE", PLAYER_GREEN, ILI9341_BLACK);
    drawButton(shopButton(), "SHOP", PLAYER_GREEN, ILI9341_BLACK);
    if (specialStoreUnlocked()) {
        drawButton(SPECIAL_SHOP_BUTTON, "SPECIAL SHOP", ACCENT_CYAN,
            ILI9341_BLACK);
    }
    drawButton(profileButton(), "PROFILE", PLAYER_GREEN, ILI9341_BLACK);
    drawButton(trainingButton(), "SKILLS TRAINING", PLAYER_GREEN,
        ILI9341_BLACK);
    drawButton(SAVE_BUTTON, "SAVE", PLAYER_GREEN, ILI9341_BLACK);
    playAnimation(game.playerIndex, Action::Default, EXPLORE_IMAGE, true);
}

uint16_t hpColor(uint8_t currentHp, uint8_t startingHp) {
    if (startingHp == 0 ||
        static_cast<uint16_t>(currentHp) * 100 <=
            static_cast<uint16_t>(startingHp) * 40) {
        return ILI9341_RED;
    }
    return ILI9341_WHITE;
}

// Prints text with a black outline, so it can be read on any background.
void printOutlined(const char *text, int x, int y, uint8_t textSize,
    uint16_t color) {
    tft.setTextSize(textSize);
    tft.setTextColor(ILI9341_BLACK);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx != 0 || dy != 0) {
                tft.setCursor(x + dx, y + dy);
                tft.print(text);
            }
        }
    }
    tft.setTextColor(color);
    tft.setCursor(x, y);
    tft.print(text);
}

void drawHpIndicator(bool isPlayer, uint8_t currentHp, uint8_t startingHp) {
    uint16_t color = hpColor(currentHp, startingHp);
    char hpText[12];
    snprintf(hpText, sizeof(hpText), "%u HP",
        static_cast<unsigned>(currentHp));
    int textWidth = static_cast<int>(strlen(hpText)) * 12;
    int textX = isPlayer ? 8 : SCREEN_WIDTH - textWidth - 8;
    printOutlined(hpText, textX, 5, 2, color);

    if (currentHp == 0 || startingHp == 0) {
        return;
    }

    int lineLength = static_cast<int>(currentHp) * HP_BAR_HEIGHT /
        startingHp;
    int lineX = isPlayer ? 2 : SCREEN_WIDTH - 5;
    tft.fillRect(lineX - 1, HP_BAR_BOTTOM - lineLength - 1, 5, lineLength + 2,
        ILI9341_BLACK);
    tft.fillRect(lineX, HP_BAR_BOTTOM - lineLength, 3, lineLength, color);
}

// Writes damage as dX or dX+C.
void formatDamage(char *text, size_t capacity, uint8_t dieSides,
    uint8_t damageBonus) {
    if (damageBonus > 0) {
        snprintf(text, capacity, "d%u+%u", static_cast<unsigned>(dieSides),
            static_cast<unsigned>(damageBonus));
    } else {
        snprintf(text, capacity, "d%u", static_cast<unsigned>(dieSides));
    }
}

void drawCurrentWeapon() {
    char damage[12];
    char text[96];
    if (game.weapon == NO_ITEM) {
        formatDamage(damage, sizeof(damage), UNARMED_DIE_SIDES, 0);
    } else {
        formatDamage(damage, sizeof(damage), items[game.weapon].dieSides,
            items[game.weapon].damageBonus);
    }
    bool spell = game.weapon != NO_ITEM && items[game.weapon].isSpell;
    int length = snprintf(text, sizeof(text), "%s: %.22s (%s)",
        spell ? "Spell" : "Weapon",
        game.weapon == NO_ITEM ? "none" : items[game.weapon].name, damage);
    if (game.boostTurns > 0) {
        snprintf(text + length, sizeof(text) - length, " +%u, %u %s",
            static_cast<unsigned>(game.boostDamage),
            static_cast<unsigned>(game.boostTurns),
            game.boostTurns == 1 ? "turn" : "turns");
    }
    printOutlined(text,
        (SCREEN_WIDTH - static_cast<int>(strlen(text)) * 6) / 2, 146, 1,
        ACCENT_CYAN);
}

// The message can have several lines, separated by newlines.
void drawCombatMessage() {
    tft.fillRect(6, COMBAT_MESSAGE_Y, SCREEN_WIDTH - 12,
        COMBAT_MESSAGE_HEIGHT, PANEL_BACKGROUND);
    char text[MESSAGE_BUFFER_SIZE];
    snprintf(text, sizeof(text), "%s", game.combatMessage);
    int y = COMBAT_MESSAGE_Y + 10;
    char *position = nullptr;
    for (char *line = strtok_r(text, "\n", &position); line != nullptr;
        line = strtok_r(nullptr, "\n", &position)) {
        drawCenteredText(line, y, 1, ILI9341_WHITE);
        y += 14;
    }
    drawCenteredText("Tap to continue",
        COMBAT_MESSAGE_Y + COMBAT_MESSAGE_HEIGHT - 13, 1, DISABLED_GREY);
}

const ImageBox PLAYER_IMAGE = {35, 28};
const ImageBox MONSTER_IMAGE = {185, 28};

// Draws one side as a still and plays an animation on the other.
void drawCombatImages() {
    uint8_t monster = monsterActor(game.monsterIndex);
    switch (game.combatStep) {
        case CombatStep::Choosing:
        case CombatStep::Notice:
            drawStill(game.playerIndex, Action::Default, 0, PLAYER_IMAGE);
            playAnimation(monster, Action::Default, MONSTER_IMAGE, true);
            break;
        case CombatStep::PlayerTurn:
            drawStill(monster, Action::Default, 0, MONSTER_IMAGE);
            playAnimation(game.playerIndex, game.turnIsAttack
                ? attackAction(game.playerIndex) : Action::Default,
                PLAYER_IMAGE, false);
            break;
        case CombatStep::MonsterTurn:
            drawStill(game.playerIndex, Action::Default, 0, PLAYER_IMAGE);
            playAnimation(monster, game.turnIsAttack
                ? attackAction(monster) : Action::Default,
                MONSTER_IMAGE, false);
            break;
        case CombatStep::MonsterDies:
            drawStill(game.playerIndex, Action::Default, 0, PLAYER_IMAGE);
            playAnimation(monster, Action::Dies, MONSTER_IMAGE, false);
            break;
        case CombatStep::PlayerWins:
            // The defeated monster is still on the screen, see nextCombatStep()
            playAnimation(game.playerIndex, Action::Wins, PLAYER_IMAGE,
                false);
            break;
        case CombatStep::PlayerDies:
            drawStill(monster, Action::Default, 0, MONSTER_IMAGE);
            playAnimation(game.playerIndex, Action::Dies, PLAYER_IMAGE,
                false);
            break;
    }
}

// Redraws what changes during a battle. The images are drawn over the old
// ones, so they do not flicker.
void updateCombatScreen() {
    stopAnimation();
    clearCombatArea(0, 0, SCREEN_WIDTH, HP_BAR_TOP - 2);
    clearCombatArea(0, HP_BAR_TOP - 2, 8, HP_BAR_HEIGHT + 4);
    clearCombatArea(SCREEN_WIDTH - 8, HP_BAR_TOP - 2, 8, HP_BAR_HEIGHT + 4);
    drawHpIndicator(true, game.playerHp, game.playerStartingHp);
    drawHpIndicator(false, game.monsterHp, game.monsterStartingHp);
    clearCombatArea(8, 144, SCREEN_WIDTH - 16, 14);
    drawCurrentWeapon();

    clearCombatArea(0, 158, SCREEN_WIDTH, SCREEN_HEIGHT - 158);
    if (game.combatStep != CombatStep::Choosing) {
        drawCombatMessage();
    } else {
        drawButton(ATTACK_BUTTON, "ATTACK", 0xA145, ILI9341_WHITE);
        drawButton(WEAPON_BUTTON, "CHANGE WEAPON", 0xA145, ILI9341_WHITE);
        drawButton(POTION_BUTTON, "USE POTION", 0xA145, ILI9341_WHITE);
        drawButton(robButton(), "ROB", 0xA145, ILI9341_WHITE);
        drawButton(runButton(), "RUN", 0xA145, ILI9341_WHITE);
        if (playerCastsSpells()) {
            drawButton(CAST_BUTTON, "CAST SPELL", 0xA145, ILI9341_WHITE);
        }
    }
    drawCombatImages();
}

void drawActorName(const char *name, const ImageBox &image) {
    int textWidth = static_cast<int>(strlen(name)) * 6;
    printOutlined(name, image.x + (IMAGE_SIZE - textWidth) / 2, 132, 1,
        ILI9341_WHITE);
}

void drawCombatScreen() {
    clearCombatArea(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    drawActorName(game.playerName, PLAYER_IMAGE);
    drawActorName(game.monsterName, MONSTER_IMAGE);
    updateCombatScreen();
}

void drawGameOverScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("GAME OVER", 6, 3, ILI9341_RED);
    char text[MAX_NAME_LENGTH + 16];
    snprintf(text, sizeof(text), "%s defeated by", game.characterName);
    drawCenteredText(text, 36, 2, ILI9341_WHITE);
    drawCenteredText(game.monsterName, 162, 2, ILI9341_WHITE);
    drawButton(playAgainButton(), "PLAY AGAIN", PLAYER_GREEN,
        ILI9341_BLACK);
    playAnimation(monsterActor(game.monsterIndex), Action::Wins, {110, 58},
        false);
}

void drawImageProblemsScreen();
void drawLoadScreen();
void drawNameScreen();
void drawStoreScreen();
void drawProfileScreen();
void drawPickerScreen();
void drawTrainingScreen();

void drawCurrentScreen() {
    stopAnimation();
    switch (game.screen) {
        case Screen::ImageProblems:
            drawImageProblemsScreen();
            break;
        case Screen::CharacterSelection:
            drawCharacterSelectionScreen();
            break;
        case Screen::LoadGame:
            drawLoadScreen();
            break;
        case Screen::NameEntry:
            drawNameScreen();
            break;
        case Screen::Explore:
            drawExploreScreen();
            break;
        case Screen::Store:
            drawStoreScreen();
            break;
        case Screen::Profile:
            drawProfileScreen();
            break;
        case Screen::Combat:
            drawCombatScreen();
            break;
        case Screen::Picker:
            drawPickerScreen();
            break;
        case Screen::Training:
            drawTrainingScreen();
            break;
        case Screen::GameOver:
            drawGameOverScreen();
            break;
    }
}

int rollDie(uint8_t sides) {
    return 1 + static_cast<int>(randomBelow(sides));
}

// A hit needs d20 + bonus to be at least the defender's armor class.
bool attackHits(int bonus, int defenderArmor) {
    int roll = rollDie(HIT_DIE_SIDES);
    bool hit = roll + bonus >= defenderArmor;
    Serial.printf("Attack: rolled %d%+d against armor %d: %s\n", roll, bonus,
        defenderArmor, hit ? "hit" : "miss");
    return hit;
}

uint8_t rollDamage(uint8_t dieSides, uint8_t damageBonus) {
    return dieSides == 0 ? 0
        : static_cast<uint8_t>(rollDie(dieSides) + damageBonus);
}

// Spells use the magic skill, everything else uses the fighting skill.
int playerHitBonus() {
    bool spell = game.weapon != NO_ITEM && items[game.weapon].isSpell;
    return playerSkill(spell ? SKILL_MAGIC : SKILL_FIGHTING);
}

// A weapon's "miss" value scales the chance to miss: with miss=0.5 half of the
// attacks that would have missed hit instead, with miss=0 all of them do.
bool playerAttackHits() {
    if (attackHits(playerHitBonus(), monsters[game.monsterIndex].armor)) {
        return true;
    }
    uint8_t missPercent = game.weapon == NO_ITEM
        ? NORMAL_MISS : items[game.weapon].missPercent;
    bool hit = missPercent < NORMAL_MISS && randomBelow(100) >= missPercent;
    if (hit) {
        Serial.println("Attack: the weapon's miss value turns it into a hit");
    }
    return hit;
}

// Damage added by the weapon's special features and by a boost spell.
int bonusDamage() {
    int bonus = game.turnBoost;
    if (game.weapon == NO_ITEM) {
        return bonus;
    }
    const StoreItem &weapon = items[game.weapon];
    if (weapon.versusDamage > 0 &&
        strcasecmp(weapon.versusMonster, game.monsterName) == 0) {
        bonus += weapon.versusDamage;
    }
    if ((weapon.extraDamageWhen == ExtraDamage::WhenHurt &&
            game.monsterHp < game.monsterStartingHp) ||
        (weapon.extraDamageWhen == ExtraDamage::WhenHalfHealth &&
            game.monsterHp * 2 <= game.monsterStartingHp)) {
        bonus += weapon.extraDamage;
    }
    return bonus;
}

uint8_t rollPlayerDamage() {
    if (game.weapon == NO_ITEM) {
        return rollDamage(UNARMED_DIE_SIDES, 0);
    }
    return rollDamage(items[game.weapon].dieSides,
        items[game.weapon].damageBonus);
}

int playerArmor() {
    return PLAYER_BASE_ARMOR +
        (game.armor == NO_ITEM ? 0 : items[game.armor].armor);
}

uint8_t applyDamage(uint8_t currentHp, uint8_t damage) {
    return damage >= currentHp ? 0 : currentHp - damage;
}

void startCombatStep(CombatStep step, const char *message) {
    snprintf(game.combatMessage, sizeof(game.combatMessage), "%s", message);
    game.combatStep = step;
    game.combatStepStartedAt = millis();
    if (game.screen == Screen::Combat) {
        updateCombatScreen();
    }
}

// Level 1 starts at 0 XP, level 2 at 100 XP, level 3 at 200 XP and so on.
uint32_t playerLevel() {
    return 1 + game.xp / XP_PER_LEVEL;
}

// Returns true if the player reached a new level, which raises their HP and
// heals them completely.
bool gainXp(uint32_t xp) {
    uint32_t oldLevel = playerLevel();
    game.xp = std::min(MAX_XP, game.xp + xp);
    uint32_t levels = playerLevel() - oldLevel;
    if (levels == 0) {
        return false;
    }
    game.playerStartingHp = std::min<uint32_t>(255,
        game.playerStartingHp + levels * LEVEL_HP_BONUS);
    game.playerHp = game.playerStartingHp;
    return true;
}

void showMonsterDeath() {
    char message[MESSAGE_BUFFER_SIZE];
    snprintf(message, sizeof(message), "%s defeated!", game.monsterName);
    startCombatStep(CombatStep::MonsterDies, message);
}

// Gives the player the monster's XP and gold, and one of the items it can drop.
void collectRewards() {
    const Monster &monster = monsters[game.monsterIndex];
    char message[MESSAGE_BUFFER_SIZE];
    int length = snprintf(message, sizeof(message),
        "You win!\nYou get %lu XP", static_cast<unsigned long>(monster.xp));
    if (game.monsterGold > 0) {
        game.gold += game.monsterGold;
        length += snprintf(message + length, sizeof(message) - length,
            " and %lu gold", static_cast<unsigned long>(game.monsterGold));
        game.monsterGold = 0;
    }
    if (monster.dropCount > 0) {
        uint8_t item = monster.drops[randomBelow(monster.dropCount)];
        if (game.owned[item] < MAX_OWNED) {
            ++game.owned[item];
        }
        length += snprintf(message + length, sizeof(message) - length,
            "\nIt dropped: %s", items[item].name);
    }
    if (gainXp(monster.xp)) {
        snprintf(message + length, sizeof(message) - length,
            "\nLEVEL %lu! You now have %u HP",
            static_cast<unsigned long>(playerLevel()),
            static_cast<unsigned>(game.playerHp));
    }
    startCombatStep(CombatStep::PlayerWins, message);
}

// Call once before every action that uses the player's turn. Returns true if
// poison finished the monster, in which case the action does not happen.
bool startPlayerTurn() {
    game.turnNote[0] = '\0';
    game.turnIsAttack = false;
    game.turnBoost = 0;
    if (game.boostTurns > 0) {
        --game.boostTurns;
        game.turnBoost = game.boostDamage;
    }
    if (game.monsterPoisonTurns > 0) {
        --game.monsterPoisonTurns;
        game.monsterHp = applyDamage(game.monsterHp,
            game.monsterPoisonDamage);
        snprintf(game.turnNote, sizeof(game.turnNote),
            "Poison hurts %s for %u HP", game.monsterName,
            static_cast<unsigned>(game.monsterPoisonDamage));
        if (game.monsterHp == 0) {
            char message[MESSAGE_BUFFER_SIZE];
            snprintf(message, sizeof(message), "%s\n%s defeated!",
                game.turnNote, game.monsterName);
            startCombatStep(CombatStep::MonsterDies, message);
            return true;
        }
    }
    return false;
}

// Shows what the player did. The monster attacks next, unless it is defeated.
void finishPlayerTurn(const char *action) {
    char message[MESSAGE_BUFFER_SIZE];
    snprintf(message, sizeof(message), "%s%s%s", action,
        game.turnNote[0] != '\0' ? "\n" : "", game.turnNote);
    startCombatStep(CombatStep::PlayerTurn, message);
}

void performPlayerAttack() {
    if (startPlayerTurn()) {
        return;
    }
    game.turnIsAttack = true;
    char message[MESSAGE_BUFFER_SIZE];
    if (playerAttackHits()) {
        uint8_t damage = std::min(255, rollPlayerDamage() + bonusDamage());
        game.monsterHp = applyDamage(game.monsterHp, damage);
        snprintf(message, sizeof(message), "%s hits %s for %u HP!",
            game.playerName, game.monsterName,
            static_cast<unsigned>(damage));
    } else {
        snprintf(message, sizeof(message), "%s misses!", game.playerName);
    }
    finishPlayerTurn(message);
}

// Casts a spell that boosts the player's damage or poisons the monster.
void castSpell(uint8_t index) {
    if (startPlayerTurn()) {
        return;
    }
    const StoreItem &spell = items[index];
    char message[MESSAGE_BUFFER_SIZE];
    int length = snprintf(message, sizeof(message), "%s casts %s",
        game.playerName, spell.name);
    if (spell.boostDamage > 0) {
        game.boostDamage = spell.boostDamage;
        game.boostTurns = spell.effectTurns;
        snprintf(message + length, sizeof(message) - length,
            "\n+%u damage for %u turns",
            static_cast<unsigned>(spell.boostDamage),
            static_cast<unsigned>(spell.effectTurns));
    } else {
        game.turnIsAttack = true;
        // The first turn's damage is now, unless older poison just did it
        if (game.turnNote[0] == '\0') {
            game.monsterHp = applyDamage(game.monsterHp, spell.poisonDamage);
            snprintf(game.turnNote, sizeof(game.turnNote),
                "Poison hurts %s for %u HP", game.monsterName,
                static_cast<unsigned>(spell.poisonDamage));
        }
        game.monsterPoisonDamage = spell.poisonDamage;
        game.monsterPoisonTurns = spell.effectTurns - 1;
    }
    finishPlayerTurn(message);
}

// Tries to steal half of the monster's gold. Either way the monster attacks.
void performTheft() {
    char message[MESSAGE_BUFFER_SIZE];
    if (game.monsterGold == 0) {
        snprintf(message, sizeof(message), "%s has no gold to steal",
            game.monsterName);
        startCombatStep(CombatStep::Notice, message);
        return;
    }
    if (startPlayerTurn()) {
        return;
    }
    int roll = rollDie(HIT_DIE_SIDES);
    int skill = playerSkill(SKILL_THEFT);
    Serial.printf("Theft: rolled %d%+d, needs more than %d\n", roll, skill,
        THEFT_TARGET);
    if (roll + skill > THEFT_TARGET) {
        uint32_t stolen = (game.monsterGold + 1) / 2;  // rounds up
        game.monsterGold -= stolen;
        game.gold += stolen;
        snprintf(message, sizeof(message), "%s steals %lu gold!",
            game.playerName, static_cast<unsigned long>(stolen));
    } else {
        snprintf(message, sizeof(message), "%s fails to steal any gold",
            game.playerName);
    }
    finishPlayerTurn(message);
}

void showPlayerDeath() {
    char message[MESSAGE_BUFFER_SIZE];
    snprintf(message, sizeof(message), "%s was defeated by %s!",
        game.playerName, game.monsterName);
    startCombatStep(CombatStep::PlayerDies, message);
}

// Poison hurts first, then the monster attacks. Poison does its damage at
// most once per turn, and a new hit makes it last its full time again.
void performMonsterCounterattack() {
    const Monster &monster = monsters[game.monsterIndex];
    char message[MESSAGE_BUFFER_SIZE] = "";
    int length = 0;
    uint8_t poisonDamage = 0;
    if (game.playerPoisonTurns > 0) {
        --game.playerPoisonTurns;
        poisonDamage = game.playerPoisonDamage;
        game.playerHp = applyDamage(game.playerHp, poisonDamage);
    }
    if (game.playerHp == 0) {
        showPlayerDeath();
        return;
    }
    if (attackHits(monster.attack, playerArmor())) {
        uint8_t damage = rollDamage(monster.dieSides,
            monster.damageBonus);
        game.playerHp = applyDamage(game.playerHp, damage);
        length = snprintf(message, sizeof(message),
            "%s hits %s for %u HP!", game.monsterName, game.playerName,
            static_cast<unsigned>(damage));
        if (monster.poisonSpell != NO_ITEM) {
            const StoreItem &poison = items[monster.poisonSpell];
            game.playerPoisonDamage = poison.poisonDamage;
            game.playerPoisonTurns = poison.effectTurns - 1;
            if (poisonDamage == 0) {
                poisonDamage = poison.poisonDamage;
                game.playerHp = applyDamage(game.playerHp, poisonDamage);
            }
        }
    } else {
        length = snprintf(message, sizeof(message), "%s misses!",
            game.monsterName);
    }
    if (poisonDamage > 0) {
        snprintf(message + length, sizeof(message) - length,
            "\nPoison hurts %s for %u HP", game.playerName,
            static_cast<unsigned>(poisonDamage));
    }
    game.turnIsAttack = true;
    startCombatStep(CombatStep::MonsterTurn, message);
}

// Goes on after a message was tapped or its animation has finished.
void nextCombatStep() {
    switch (game.combatStep) {
        case CombatStep::PlayerTurn:
            if (game.monsterHp == 0) {
                showMonsterDeath();
            } else {
                performMonsterCounterattack();
            }
            break;
        case CombatStep::MonsterTurn:
            if (game.playerHp == 0) {
                showPlayerDeath();
            } else {
                startCombatStep(CombatStep::Choosing, "");
            }
            break;
        case CombatStep::MonsterDies:
            skipToLastFrame();  // it stays there while the player celebrates
            collectRewards();
            break;
        case CombatStep::PlayerWins:
        case CombatStep::PlayerDies:
            game.screen = game.combatStep == CombatStep::PlayerWins
                ? Screen::Explore : Screen::GameOver;
            game.combatStep = CombatStep::Choosing;
            drawCurrentScreen();
            break;
        case CombatStep::Notice:
            startCombatStep(CombatStep::Choosing, "");
            break;
        case CombatStep::Choosing:
            break;
    }
}

// Each level after ALL_MONSTERS_LEVEL takes away the most common monster that
// is left, until MIN_MONSTER_CHOICE remain. Of two equally common monsters, the one
// listed first in monsters.csv goes first.
bool monsterAppears(uint8_t index) {
    uint16_t frequency = monsters[index].frequency;
    if (frequency == 0) {
        return false;
    }
    uint32_t total = 0;
    uint32_t moreCommon = 0;
    for (uint8_t other = 0; other < monsterCount; ++other) {
        uint16_t otherFrequency = monsters[other].frequency;
        if (otherFrequency > 0) {
            ++total;
        }
        if (otherFrequency > frequency ||
            (otherFrequency == frequency && other < index)) {
            ++moreCommon;
        }
    }
    return moreCommon + ALL_MONSTERS_LEVEL >= playerLevel() ||
        moreCommon + MIN_MONSTER_CHOICE >= total;
}

// Picks a monster by frequency: one with frequency 50 is met ten times as
// often as one with frequency 5. The total does not have to be 100.
uint8_t chooseMonster() {
    uint32_t total = 0;
    for (uint8_t index = 0; index < monsterCount; ++index) {
        if (monsterAppears(index)) {
            total += monsters[index].frequency;
        }
    }
    if (total == 0) {
        return NO_CHARACTER;
    }
    uint32_t pick = randomBelow(total);
    uint8_t index = 0;
    while (!monsterAppears(index) || pick >= monsters[index].frequency) {
        if (monsterAppears(index)) {
            pick -= monsters[index].frequency;
        }
        ++index;
    }
    return index;
}

void startEncounter() {
    uint8_t index = chooseMonster();
    if (index == NO_CHARACTER) {
        return;
    }
    const Monster &monster = monsters[index];
    game.monsterIndex = index;
    game.monsterStartingHp = monster.hp;
    game.monsterHp = monster.hp;
    game.monsterGold = monster.gold;
    snprintf(game.monsterName, sizeof(game.monsterName), "%s", monster.name);
    game.boostTurns = 0;
    game.playerPoisonTurns = 0;
    game.monsterPoisonTurns = 0;
    game.combatStep = CombatStep::Choosing;
    stopAnimation();
    chooseBackground();
    game.screen = Screen::Combat;
    drawCurrentScreen();
}

void selectPlayerCharacter(uint8_t slot) {
    if (slot >= characterCount) {
        return;
    }
    game.playerIndex = slot;
    game.playerStartingHp = characters[slot].startingHp;
    game.playerHp = game.playerStartingHp;
    game.xp = 0;
    snprintf(game.playerName, sizeof(game.playerName), "%s",
        characters[slot].name);
    givePlayerStartingItems();
    game.screen = Screen::NameEntry;
    drawCurrentScreen();
}

void openLoadScreen();

void handleCharacterSelectionTouch(int x, int y) {
    if (pointInButton(x, y, LOAD_GAME_BUTTON)) {
        openLoadScreen();
        return;
    }
    if (characterCount == 0 || y < CHARACTER_CELL_TOP ||
        y >= CHARACTER_CELL_BOTTOM) {
        return;
    }
    uint8_t slot = static_cast<uint8_t>(
        x * characterCount / SCREEN_WIDTH);
    if (slot < characterCount) {
        selectPlayerCharacter(slot);
    }
}

// ---------------------------------------------------------------------------
// Store screen
// ---------------------------------------------------------------------------

const Button BUY_TAB = {4, 2, 62, 26};
const Button OWNED_TAB = {70, 2, 62, 26};
const Button SPELLS_TAB = {136, 2, 62, 26};  // spell casters only
const Button LIST_UP = {284, 32, 32, 56};
const Button LIST_DOWN = {284, 91, 32, 56};
const Button STORE_BACK = {4, 207, 98, 30};
const Button STORE_USE = {111, 207, 98, 30};
const Button STORE_TRADE = {218, 207, 98, 30};  // BUY or SELL

bool isListed(uint8_t index) {
    const StoreItem &item = items[index];
    switch (store.tab) {
        case StoreTab::Items:
            return item.soldInStore && !item.isSpell;
        case StoreTab::Spells:
            return item.soldInStore && item.isSpell;
        case StoreTab::Owned:
            return game.owned[index] > 0;
        case StoreTab::Special:
            return item.soldInSpecialStore;
        case StoreTab::Weapons:
            return game.owned[index] > 0 && item.dieSides > 0;
        case StoreTab::Potions:
            return game.owned[index] > 0 && item.healing > 0;
        case StoreTab::CastSpells:
            return game.owned[index] > 0 && item.effectTurns > 0;
    }
    return false;
}

void buildStoreList() {
    store.listCount = 0;
    for (uint8_t index = 0; index < itemCount; ++index) {
        if (isListed(index)) {
            store.list[store.listCount++] = index;
        }
    }
    while (store.firstRow > 0 && store.firstRow >= store.listCount) {
        store.firstRow -= STORE_ROWS;
    }
    if (store.selected != NO_ITEM && store.tab == StoreTab::Owned &&
        game.owned[store.selected] == 0) {
        store.selected = NO_ITEM;
    }
}

// The item the store swaps this one for, or NO_ITEM. "trade for armor" on the
// cyclops hammer means the item named "armor" or, failing that, the one named
// "cyclops armor".
uint8_t findTrade(uint8_t index) {
    const StoreItem &item = items[index];
    if (item.tradeFor[0] == '\0') {
        return NO_ITEM;
    }
    uint8_t trade = findItem(item.tradeFor);
    if (trade == NO_ITEM) {
        char name[48];
        int firstWord = strcspn(item.name, " ");
        snprintf(name, sizeof(name), "%.*s %s", firstWord, item.name,
            item.tradeFor);
        trade = findItem(name);
    }
    return trade;
}

// True if the player has the trade item at this position in the item's price.
// The second of two equal trade items needs the player to have two of them.
bool hasTradeItem(const StoreItem &item, uint8_t position) {
    uint8_t needed = item.tradeItems[position];
    uint8_t count = 1;
    for (uint8_t other = 0; other < position; ++other) {
        if (item.tradeItems[other] == needed) {
            ++count;
        }
    }
    return game.owned[needed] >= count;
}

uint8_t countTradeItemsHeld(const StoreItem &item) {
    uint8_t held = 0;
    for (uint8_t position = 0; position < item.tradeItemCount; ++position) {
        if (hasTradeItem(item, position)) {
            ++held;
        }
    }
    return held;
}

bool canTradeFor(const StoreItem &item) {
    return item.tradeItemCount > 0 &&
        countTradeItemsHeld(item) == item.tradeItemCount;
}

// Lists the trade items after a label. Can list only the ones still missing.
void formatTradeItems(char *text, size_t capacity, const char *label,
    const StoreItem &item, bool missingOnly) {
    size_t length = snprintf(text, capacity, "%s", label);
    const char *separator = " ";
    for (uint8_t position = 0; position < item.tradeItemCount &&
        length < capacity; ++position) {
        if (missingOnly && hasTradeItem(item, position)) {
            continue;
        }
        length += snprintf(text + length, capacity - length, "%s%s",
            separator, items[item.tradeItems[position]].name);
        separator = ", ";
    }
}

void drawStoreTab(const Button &button, const char *label, StoreTab tab) {
    bool active = store.tab == tab;
    drawButton(button, label, active ? ACCENT_CYAN : PANEL_BACKGROUND,
        active ? ILI9341_BLACK : ILI9341_WHITE);
}

void drawStoreHeader() {
    tft.fillRect(0, 0, SCREEN_WIDTH, 30, SCREEN_BACKGROUND);
    if (store.tab == StoreTab::Special) {
        tft.setTextSize(2);
        tft.setTextColor(ACCENT_CYAN);
        tft.setCursor(8, 8);
        tft.print("SPECIAL SHOP");
    } else {
        drawStoreTab(BUY_TAB, "BUY", StoreTab::Items);
        drawStoreTab(OWNED_TAB, "MY ITEMS", StoreTab::Owned);
        if (playerCastsSpells()) {
            drawStoreTab(SPELLS_TAB, "SPELLS", StoreTab::Spells);
        }
    }
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(204, 5);
    tft.printf("Gold %lu", static_cast<unsigned long>(game.gold));
    tft.setTextColor(hpColor(game.playerHp, game.playerStartingHp));
    tft.setCursor(204, 18);
    tft.printf("HP %u / %u", static_cast<unsigned>(game.playerHp),
        static_cast<unsigned>(game.playerStartingHp));
}

void drawStoreList() {
    tft.fillRect(0, STORE_LIST_Y, SCREEN_WIDTH, STORE_ROWS * STORE_ROW_HEIGHT,
        SCREEN_BACKGROUND);
    if (store.listCount == 0) {
        const char *text = "Nothing for sale";
        if (store.tab == StoreTab::Owned) {
            text = "You have no items";
        } else if (store.tab == StoreTab::Weapons) {
            text = "You have no weapons";
        } else if (store.tab == StoreTab::Potions) {
            text = "You have no potions";
        } else if (store.tab == StoreTab::CastSpells) {
            text = "You have no spells to cast";
        }
        drawCenteredText(text, 84, 1, ILI9341_WHITE);
        return;
    }
    for (uint8_t row = 0; row < STORE_ROWS &&
        store.firstRow + row < store.listCount; ++row) {
        uint8_t index = store.list[store.firstRow + row];
        const StoreItem &item = items[index];
        bool selected = index == store.selected;
        int y = STORE_LIST_Y + row * STORE_ROW_HEIGHT;
        uint16_t textColor = selected ? ILI9341_BLACK : ILI9341_WHITE;
        tft.fillRect(4, y, STORE_LIST_WIDTH, STORE_ROW_HEIGHT - 2,
            selected ? ACCENT_CYAN : PANEL_BACKGROUND);
        tft.setTextSize(1);
        tft.setTextColor(textColor);
        tft.setCursor(10, y + 7);
        tft.print(item.name);

        char detail[32] = "";
        if (store.tab == StoreTab::Owned) {
            bool equipped = index == game.weapon || index == game.armor;
            const char *prefix = equipped ? "equipped  " : "";
            if (item.isSpell) {
                snprintf(detail, sizeof(detail), "%sspell", prefix);
            } else {
                snprintf(detail, sizeof(detail), "%sx%u", prefix,
                    static_cast<unsigned>(game.owned[index]));
            }
        } else if (store.tab == StoreTab::Weapons) {
            char damage[12];
            formatDamage(damage, sizeof(damage), item.dieSides,
                item.damageBonus);
            snprintf(detail, sizeof(detail), "%s%s",
                index == game.weapon ? "equipped  " : "", damage);
        } else if (store.tab == StoreTab::Potions) {
            snprintf(detail, sizeof(detail), "heals %u HP  x%u",
                static_cast<unsigned>(item.healing),
                static_cast<unsigned>(game.owned[index]));
        } else if (store.tab == StoreTab::CastSpells) {
            snprintf(detail, sizeof(detail), "%s%u damage, %u turns",
                item.boostDamage > 0 ? "+" : "", static_cast<unsigned>(
                    std::max(item.boostDamage, item.poisonDamage)),
                static_cast<unsigned>(item.effectTurns));
        } else if (store.tab == StoreTab::Special) {
            snprintf(detail, sizeof(detail), "you have %u of %u",
                static_cast<unsigned>(countTradeItemsHeld(item)),
                static_cast<unsigned>(item.tradeItemCount));
            if (!selected && !canTradeFor(item)) {
                tft.setTextColor(DISABLED_GREY);
            }
        } else if (item.isSpell && game.owned[index] > 0) {
            snprintf(detail, sizeof(detail), "known");
        } else {
            snprintf(detail, sizeof(detail), "%lu gold",
                static_cast<unsigned long>(item.price));
            if (!selected && item.price > game.gold) {
                tft.setTextColor(DISABLED_GREY);
            }
        }
        tft.setCursor(4 + STORE_LIST_WIDTH - 6 -
            static_cast<int>(strlen(detail)) * 6, y + 7);
        tft.print(detail);
    }
    if (store.listCount > STORE_ROWS) {
        bool canGoUp = store.firstRow > 0;
        bool canGoDown = store.firstRow + STORE_ROWS < store.listCount;
        drawButton(LIST_UP, "UP", PANEL_BACKGROUND,
            canGoUp ? ILI9341_WHITE : ILI9341_DARKGREY);
        drawButton(LIST_DOWN, "DOWN", PANEL_BACKGROUND,
            canGoDown ? ILI9341_WHITE : ILI9341_DARKGREY);
    }
}

// Prints the description on one or two lines, breaking at a space.
void drawStoreDescription(const char *text) {
    size_t split = strlen(text);
    if (split > STORE_LINE_CHARS) {
        split = STORE_LINE_CHARS;
        while (split > 0 && text[split] != ' ') {
            --split;
        }
        if (split == 0) {
            split = STORE_LINE_CHARS;
        }
    }
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(8, 154);
    tft.printf("%.*s", static_cast<int>(split), text);
    text += split;
    while (*text == ' ') {
        ++text;
    }
    tft.setCursor(8, 165);
    tft.printf("%.*s", static_cast<int>(STORE_LINE_CHARS), text);
}

void drawStoreDetails() {
    tft.fillRect(0, 150, SCREEN_WIDTH, SCREEN_HEIGHT - 150,
        SCREEN_BACKGROUND);
    tft.fillRect(4, 150, SCREEN_WIDTH - 8, 53, PANEL_BACKGROUND);
    drawButton(STORE_BACK, "BACK", PLAYER_GREEN, ILI9341_BLACK);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(8, 190);
    tft.print(store.message);
    if (store.selected == NO_ITEM) {
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(8, 154);
        tft.print("Tap an item to see what it does");
        return;
    }

    const StoreItem &item = items[store.selected];
    drawStoreDescription(item.description);
    tft.setTextColor(ACCENT_CYAN);
    tft.setCursor(8, 177);
    if (item.dieSides > 0) {
        tft.printf("Damage d%u", static_cast<unsigned>(item.dieSides));
        if (item.damageBonus > 0) {
            tft.printf("+%u", static_cast<unsigned>(item.damageBonus));
        }
        tft.print("  ");
    }
    if (item.armor > 0) {
        tft.printf("Armor +%u  ", static_cast<unsigned>(item.armor));
    }
    if (item.healing > 0) {
        tft.printf("Heals %u HP  ", static_cast<unsigned>(item.healing));
    }

    if (store.tab == StoreTab::Special) {
        tft.printf("You own %u",
            static_cast<unsigned>(game.owned[store.selected]));
        if (store.message[0] == '\0') {
            char text[STORE_LINE_CHARS + 1];
            formatTradeItems(text, sizeof(text), "Trade for:", item, false);
            tft.setTextColor(ILI9341_YELLOW);
            tft.setCursor(8, 190);
            tft.print(text);
        }
        drawButton(STORE_TRADE, "TRADE",
            canTradeFor(item) ? PLAYER_GREEN : DISABLED_GREY, ILI9341_BLACK);
        return;
    }
    if (store.tab != StoreTab::Owned) {
        bool known = item.isSpell && game.owned[store.selected] > 0;
        bool canBuy = item.price <= game.gold && !known;
        if (!item.isSpell) {
            tft.printf("You own %u", static_cast<unsigned>(
                game.owned[store.selected]));
        } else if (known) {
            tft.print("You know this spell");
        }
        drawButton(STORE_TRADE, "BUY", canBuy ? PLAYER_GREEN : DISABLED_GREY,
            ILI9341_BLACK);
        return;
    }
    uint8_t trade = findTrade(store.selected);
    if (item.isSpell) {
        tft.print("Spells cannot be sold");
    } else if (trade != NO_ITEM) {
        tft.printf("Trade for %s", items[trade].name);
    } else if (item.price > 0) {
        tft.printf("Sells for %lu gold",
            static_cast<unsigned long>(item.price));
    } else {
        tft.print("Cannot be sold");
    }
    if (item.healing > 0) {
        drawButton(STORE_USE, "USE", PLAYER_GREEN, ILI9341_BLACK);
    } else if (item.dieSides > 0 || item.armor > 0) {
        bool equipped = store.selected == game.weapon ||
            store.selected == game.armor;
        drawButton(STORE_USE, equipped ? "EQUIPPED" : "EQUIP",
            equipped ? DISABLED_GREY : PLAYER_GREEN,
            ILI9341_BLACK);
    }
    if (!item.isSpell) {
        drawButton(STORE_TRADE, trade != NO_ITEM ? "TRADE" : "SELL",
            trade != NO_ITEM || item.price > 0
                ? PLAYER_GREEN : DISABLED_GREY,
            ILI9341_BLACK);
    }
}

void drawStoreScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawStoreHeader();
    drawStoreList();
    drawStoreDetails();
}

// Call after buying, selling or using an item.
void refreshStore() {
    buildStoreList();
    drawStoreHeader();
    drawStoreList();
    drawStoreDetails();
}

void showStoreTab(StoreTab tab) {
    store.tab = tab;
    store.selected = NO_ITEM;
    store.firstRow = 0;
    store.message[0] = '\0';
    buildStoreList();
}

void buySelectedItem() {
    const StoreItem &item = items[store.selected];
    uint8_t &owned = game.owned[store.selected];
    if (item.isSpell && owned > 0) {
        snprintf(store.message, sizeof(store.message),
            "You already know this spell");
    } else if (item.price > game.gold) {
        snprintf(store.message, sizeof(store.message),
            "You need %lu more gold",
            static_cast<unsigned long>(item.price - game.gold));
    } else if (owned == MAX_OWNED) {
        snprintf(store.message, sizeof(store.message),
            "You cannot carry any more");
    } else {
        game.gold -= item.price;
        ++owned;
        snprintf(store.message, sizeof(store.message), "%s",
            item.healing > 0 ? "Bought! Use it in MY ITEMS"
            : item.dieSides > 0 || item.armor > 0
                ? "Bought! Equip it in MY ITEMS"
            : item.effectTurns > 0
                ? "Bought! Cast it during a battle" : "Bought!");
    }
    refreshStore();
}

// Takes one of an item from the player, unequipping it if it was the last.
void removeItem(uint8_t index) {
    if (--game.owned[index] > 0) {
        return;
    }
    if (game.weapon == index) {
        game.weapon = NO_ITEM;
    }
    if (game.armor == index) {
        game.armor = NO_ITEM;
    }
}

// Swaps the trade items for the selected special store item.
void tradeForSelectedItem() {
    const StoreItem &item = items[store.selected];
    uint8_t &owned = game.owned[store.selected];
    if (item.tradeItemCount == 0) {
        snprintf(store.message, sizeof(store.message),
            "This cannot be traded for");
    } else if (!canTradeFor(item)) {
        formatTradeItems(store.message, sizeof(store.message),
            "You still need", item, true);
    } else if (owned == MAX_OWNED) {
        snprintf(store.message, sizeof(store.message),
            "You cannot carry any more");
    } else {
        for (uint8_t position = 0; position < item.tradeItemCount;
            ++position) {
            removeItem(item.tradeItems[position]);
        }
        ++owned;
        snprintf(store.message, sizeof(store.message), "%s",
            item.dieSides > 0 || item.armor > 0
                ? "Traded! Equip it in SHOP, MY ITEMS" : "Traded!");
    }
    refreshStore();
}

void sellSelectedItem() {
    uint8_t index = store.selected;
    const StoreItem &item = items[index];
    if (item.isSpell) {
        return;
    }
    uint8_t trade = findTrade(index);
    if (trade != NO_ITEM && game.owned[trade] == MAX_OWNED) {
        snprintf(store.message, sizeof(store.message),
            "You cannot carry any more");
    } else if (trade != NO_ITEM) {
        removeItem(index);
        ++game.owned[trade];
        snprintf(store.message, sizeof(store.message), "Traded for %s",
            items[trade].name);
    } else if (item.price == 0) {
        snprintf(store.message, sizeof(store.message),
            "The store will not buy this");
    } else {
        game.gold += item.price;
        removeItem(index);
        snprintf(store.message, sizeof(store.message), "Sold for %lu gold",
            static_cast<unsigned long>(item.price));
    }
    refreshStore();
}

void useSelectedItem() {
    const StoreItem &item = items[store.selected];
    if (item.healing > 0) {
        uint8_t healed = std::min<uint8_t>(item.healing,
            game.playerStartingHp - game.playerHp);
        if (healed == 0) {
            snprintf(store.message, sizeof(store.message),
                "Your HP is already full");
        } else {
            game.playerHp += healed;
            --game.owned[store.selected];
            snprintf(store.message, sizeof(store.message), "Healed %u HP",
                static_cast<unsigned>(healed));
        }
    } else if (item.dieSides > 0 || item.armor > 0) {
        equipItem(store.selected);
        snprintf(store.message, sizeof(store.message), "Equipped");
    } else {
        return;
    }
    refreshStore();
}

// Handles UP and DOWN. Returns the item that was tapped, or NO_ITEM.
uint8_t handleListTouch(int x, int y) {
    if (y < STORE_LIST_Y ||
        y >= STORE_LIST_Y + STORE_ROWS * STORE_ROW_HEIGHT) {
        return NO_ITEM;
    }
    if (pointInButton(x, y, LIST_UP)) {
        if (store.firstRow > 0) {
            store.firstRow -= STORE_ROWS;
            drawStoreList();
        }
        return NO_ITEM;
    }
    if (pointInButton(x, y, LIST_DOWN)) {
        if (store.firstRow + STORE_ROWS < store.listCount) {
            store.firstRow += STORE_ROWS;
            drawStoreList();
        }
        return NO_ITEM;
    }
    int position = store.firstRow + (y - STORE_LIST_Y) / STORE_ROW_HEIGHT;
    return position < store.listCount ? store.list[position] : NO_ITEM;
}

void handleStoreTouch(int x, int y) {
    uint8_t tapped = handleListTouch(x, y);
    if (tapped != NO_ITEM) {
        store.selected = tapped;
        store.message[0] = '\0';
        drawStoreList();
        drawStoreDetails();
        return;
    }
    if (pointInButton(x, y, STORE_BACK)) {
        game.screen = Screen::Explore;
        drawCurrentScreen();
    } else if (store.tab == StoreTab::Special) {
        if (store.selected != NO_ITEM && pointInButton(x, y, STORE_TRADE)) {
            tradeForSelectedItem();
        }
    } else if (pointInButton(x, y, BUY_TAB)) {
        showStoreTab(StoreTab::Items);
        drawStoreScreen();
    } else if (pointInButton(x, y, OWNED_TAB)) {
        showStoreTab(StoreTab::Owned);
        drawStoreScreen();
    } else if (playerCastsSpells() && pointInButton(x, y, SPELLS_TAB)) {
        showStoreTab(StoreTab::Spells);
        drawStoreScreen();
    } else if (store.selected != NO_ITEM) {
        if (pointInButton(x, y, STORE_TRADE)) {
            if (store.tab == StoreTab::Owned) {
                sellSelectedItem();
            } else {
                buySelectedItem();
            }
        } else if (store.tab == StoreTab::Owned &&
            pointInButton(x, y, STORE_USE)) {
            useSelectedItem();
        }
    }
}

// ---------------------------------------------------------------------------
// Weapon and potion lists opened during a battle
// ---------------------------------------------------------------------------

void openPicker(StoreTab tab) {
    showStoreTab(tab);
    game.screen = Screen::Picker;
    drawCurrentScreen();
}

void drawPickerScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText(store.tab == StoreTab::Weapons ? "CHANGE WEAPON"
        : store.tab == StoreTab::Potions ? "USE POTION" : "CAST SPELL",
        8, 2, ILI9341_WHITE);
    drawStoreList();
    tft.setTextSize(1);
    tft.setTextColor(hpColor(game.playerHp, game.playerStartingHp));
    tft.setCursor(8, 160);
    tft.printf("HP %u / %u", static_cast<unsigned>(game.playerHp),
        static_cast<unsigned>(game.playerStartingHp));
    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(8, 180);
    tft.print(store.message);
    drawButton(STORE_BACK, "BACK", PLAYER_GREEN, ILI9341_BLACK);
}

void drinkPotion(uint8_t index) {
    uint8_t healed = std::min<uint8_t>(items[index].healing,
        game.playerStartingHp - game.playerHp);
    if (healed == 0) {
        snprintf(store.message, sizeof(store.message),
            "Your HP is already full");
        drawPickerScreen();
        return;
    }
    game.screen = Screen::Combat;
    drawCurrentScreen();
    if (POTION_USES_TURN && startPlayerTurn()) {
        return;
    }
    game.playerHp += healed;
    --game.owned[index];
    char message[MESSAGE_BUFFER_SIZE];
    snprintf(message, sizeof(message), "%s heals %u HP", game.playerName,
        static_cast<unsigned>(healed));
    if (POTION_USES_TURN) {
        finishPlayerTurn(message);
    } else {
        startCombatStep(CombatStep::Notice, message);
    }
}

void handlePickerTouch(int x, int y) {
    uint8_t tapped = handleListTouch(x, y);
    if (tapped != NO_ITEM && store.tab == StoreTab::Potions) {
        drinkPotion(tapped);
        return;
    }
    if (tapped != NO_ITEM && store.tab == StoreTab::CastSpells) {
        game.screen = Screen::Combat;
        drawCurrentScreen();
        castSpell(tapped);
        return;
    }
    if (tapped != NO_ITEM) {
        equipItem(tapped);
    } else if (!pointInButton(x, y, STORE_BACK)) {
        return;
    }
    game.screen = Screen::Combat;
    drawCurrentScreen();
}

// ---------------------------------------------------------------------------
// Profile screen
// ---------------------------------------------------------------------------

const Button PROFILE_BACK = {4, 207, 98, 30};
const Button PROFILE_MORE = {218, 207, 98, 30};

uint8_t inventoryEntryCount() {
    uint8_t count = 0;
    for (uint8_t index = 0; index < itemCount; ++index) {
        if (game.owned[index] > 0) {
            ++count;
        }
    }
    return count;
}

void drawProfileLine(int row, const char *label, const char *value,
    uint16_t valueColor) {
    int y = 31 + row * 12;
    tft.setTextSize(1);
    tft.setTextColor(ACCENT_CYAN);
    tft.setCursor(124, y);
    tft.print(label);
    tft.setTextColor(valueColor);
    tft.setCursor(196, y);
    tft.print(value);
}

void drawProfileInventory() {
    tft.fillRect(4, 128, SCREEN_WIDTH - 8, 76, PANEL_BACKGROUND);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(8, 131);
    tft.print("INVENTORY");
    uint8_t count = inventoryEntryCount();
    if (count == 0) {
        drawCenteredText("Nothing", 160, 1, ILI9341_WHITE);
        return;
    }
    if (game.weapon != NO_ITEM || game.armor != NO_ITEM) {
        tft.setTextColor(ACCENT_CYAN);
        tft.setCursor(238, 131);
        tft.print("= equipped");
        tft.fillRect(226, 131, 7, 7, ACCENT_CYAN);
    }

    // Two columns, filled top to bottom
    int position = -profilePage * PROFILE_PAGE_SIZE;
    for (uint8_t entry = 0; entry < itemCount; ++entry) {
        if (game.owned[entry] == 0) {
            continue;
        }
        if (position >= 0 && position < PROFILE_PAGE_SIZE) {
            bool equipped = entry == game.weapon || entry == game.armor;
            tft.setTextColor(equipped ? ACCENT_CYAN : ILI9341_WHITE);
            tft.setCursor(position < PROFILE_ROWS ? 8 : 164,
                144 + position % PROFILE_ROWS * 12);
            if (items[entry].isSpell) {
                tft.printf("%.17s (spell)", items[entry].name);
            } else if (game.owned[entry] > 1) {
                tft.printf("%.22s x%u", items[entry].name,
                    static_cast<unsigned>(game.owned[entry]));
            } else {
                tft.printf("%.25s", items[entry].name);
            }
        }
        ++position;
    }
}

void drawProfileScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("PROFILE", 6, 2, ILI9341_WHITE);
    tft.drawRect(4, 24, 108, 102, ACCENT_CYAN);
    drawStill(game.playerIndex, Action::Default, 0, {8, 25});

    char value[24];
    drawProfileLine(0, "Type", game.playerName, ILI9341_WHITE);
    snprintf(value, sizeof(value), "%lu",
        static_cast<unsigned long>(playerLevel()));
    drawProfileLine(1, "Level", value, ILI9341_WHITE);
    snprintf(value, sizeof(value), "%lu / %lu",
        static_cast<unsigned long>(game.xp),
        static_cast<unsigned long>(playerLevel() * XP_PER_LEVEL));
    drawProfileLine(2, "XP", value, ILI9341_WHITE);
    snprintf(value, sizeof(value), "%u / %u",
        static_cast<unsigned>(game.playerHp),
        static_cast<unsigned>(game.playerStartingHp));
    drawProfileLine(3, "HP", value,
        hpColor(game.playerHp, game.playerStartingHp));
    snprintf(value, sizeof(value), "%lu",
        static_cast<unsigned long>(game.gold));
    drawProfileLine(4, "Gold", value, ILI9341_YELLOW);
    for (uint8_t skill = 0; skill < SKILL_COUNT; ++skill) {
        formatSkill(value, sizeof(value), skill);
        drawProfileLine(5 + skill, SKILL_NAMES[skill], value, ILI9341_WHITE);
    }

    drawProfileInventory();
    drawButton(PROFILE_BACK, "BACK", PLAYER_GREEN, ILI9341_BLACK);
    if (inventoryEntryCount() > PROFILE_PAGE_SIZE) {
        drawButton(PROFILE_MORE, "MORE ITEMS", PLAYER_GREEN, ILI9341_BLACK);
    }
}

void handleProfileTouch(int x, int y) {
    if (pointInButton(x, y, PROFILE_BACK)) {
        game.screen = Screen::Explore;
        drawCurrentScreen();
    } else if (pointInButton(x, y, PROFILE_MORE) &&
        inventoryEntryCount() > PROFILE_PAGE_SIZE) {
        ++profilePage;
        if (profilePage * PROFILE_PAGE_SIZE >= inventoryEntryCount()) {
            profilePage = 0;
        }
        drawProfileInventory();
    }
}

// ---------------------------------------------------------------------------
// Skills training screen
// ---------------------------------------------------------------------------

const Button TRAINING_BACK = {4, 207, 98, 30};
const char *const SKILL_HELP[SKILL_COUNT] = {
    "Hit more often with spells",
    "Rob monsters more often",
    "Hit more often with weapons"
};

Button trainButton(uint8_t skill) {
    Button button = {214, 38 + skill * 48, 98, 36};
    return button;
}

void drawTrainingScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("SKILLS TRAINING", 8, 2, ILI9341_WHITE);
    char text[32];
    for (uint8_t skill = 0; skill < SKILL_COUNT; ++skill) {
        Button button = trainButton(skill);
        tft.fillRect(4, button.y - 4, SCREEN_WIDTH - 8, 44, PANEL_BACKGROUND);
        tft.setTextSize(2);
        tft.setTextColor(ACCENT_CYAN);
        tft.setCursor(10, button.y + 1);
        tft.print(SKILL_NAMES[skill]);
        formatSkill(text, sizeof(text), skill);
        tft.setTextSize(1);
        tft.setTextColor(ILI9341_YELLOW);
        tft.setCursor(118, button.y + 5);
        tft.print(text);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(10, button.y + 24);
        tft.print(SKILL_HELP[skill]);

        bool canTrain = game.gold >= TRAINING_COST &&
            game.skills[skill] < MAX_SKILL;
        snprintf(text, sizeof(text), "TRAIN %lu gold",
            static_cast<unsigned long>(TRAINING_COST));
        drawButton(button, text, canTrain ? PLAYER_GREEN : DISABLED_GREY,
            ILI9341_BLACK);
    }
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(10, 186);
    tft.print(trainingMessage);
    tft.setCursor(118, 218);
    tft.printf("Gold %lu", static_cast<unsigned long>(game.gold));
    drawButton(TRAINING_BACK, "BACK", PLAYER_GREEN, ILI9341_BLACK);
}

void trainSkill(uint8_t skill) {
    if (game.skills[skill] >= MAX_SKILL) {
        snprintf(trainingMessage, sizeof(trainingMessage),
            "%s cannot go any higher", SKILL_NAMES[skill]);
    } else if (game.gold < TRAINING_COST) {
        snprintf(trainingMessage, sizeof(trainingMessage),
            "You need %lu more gold",
            static_cast<unsigned long>(TRAINING_COST - game.gold));
    } else {
        game.gold -= TRAINING_COST;
        ++game.skills[skill];
        snprintf(trainingMessage, sizeof(trainingMessage),
            game.skills[skill] == 0 ? "%s is now %d" : "%s is now %+d",
            SKILL_NAMES[skill], static_cast<int>(game.skills[skill]));
    }
    drawTrainingScreen();
}

void handleTrainingTouch(int x, int y) {
    if (pointInButton(x, y, TRAINING_BACK)) {
        game.screen = Screen::Explore;
        drawCurrentScreen();
        return;
    }
    for (uint8_t skill = 0; skill < SKILL_COUNT; ++skill) {
        if (pointInButton(x, y, trainButton(skill))) {
            trainSkill(skill);
            return;
        }
    }
}

void saveGame();

void handleExploreTouch(int x, int y) {
    if (pointInButton(x, y, exploreButton())) {
        startEncounter();
    } else if (pointInButton(x, y, shopButton())) {
        showStoreTab(StoreTab::Items);
        game.screen = Screen::Store;
        drawCurrentScreen();
    } else if (specialStoreUnlocked() &&
        pointInButton(x, y, SPECIAL_SHOP_BUTTON)) {
        showStoreTab(StoreTab::Special);
        game.screen = Screen::Store;
        drawCurrentScreen();
    } else if (pointInButton(x, y, profileButton())) {
        profilePage = 0;
        game.screen = Screen::Profile;
        drawCurrentScreen();
    } else if (pointInButton(x, y, trainingButton())) {
        trainingMessage[0] = '\0';
        game.screen = Screen::Training;
        drawCurrentScreen();
    } else if (pointInButton(x, y, SAVE_BUTTON)) {
        saveGame();
    }
}

void handleCombatTouch(int x, int y) {
    if (game.combatStep != CombatStep::Choosing) {
        nextCombatStep();
        return;
    }

    if (pointInButton(x, y, runButton())) {
        game.screen = Screen::Explore;
        drawCurrentScreen();
    } else if (pointInButton(x, y, ATTACK_BUTTON)) {
        performPlayerAttack();
    } else if (pointInButton(x, y, WEAPON_BUTTON)) {
        openPicker(StoreTab::Weapons);
    } else if (pointInButton(x, y, POTION_BUTTON)) {
        openPicker(StoreTab::Potions);
    } else if (pointInButton(x, y, robButton())) {
        performTheft();
    } else if (playerCastsSpells() && pointInButton(x, y, CAST_BUTTON)) {
        openPicker(StoreTab::CastSpells);
    }
}

void handleGameOverTouch(int x, int y) {
    if (!pointInButton(x, y, playAgainButton())) {
        return;
    }
    game.playerIndex = NO_CHARACTER;
    game.monsterIndex = NO_CHARACTER;
    game.playerHp = 0;
    game.playerStartingHp = 0;
    game.monsterHp = 0;
    game.monsterStartingHp = 0;
    game.combatStep = CombatStep::Choosing;
    game.screen = Screen::CharacterSelection;
    drawCurrentScreen();
}

void readTouchPosition(int &x, int &y) {
    TS_Point point = ts.getPoint();
    x = constrain(map(point.x, 200, 3800, 0, SCREEN_WIDTH - 1),
        0, SCREEN_WIDTH - 1);
    y = constrain(map(point.y, 200, 3800, 0, SCREEN_HEIGHT - 1),
        0, SCREEN_HEIGHT - 1);
}

// ---------------------------------------------------------------------------
// Saved games: one text file for each character in SAVE_DIRECTORY
// ---------------------------------------------------------------------------

std::vector<std::string> saveFiles;  // file names, only while loading a game
size_t firstSaveRow = 0;
char loadMessage[48];

// The name becomes a file name, so it cannot use characters FAT forbids.
bool isValidName(const char *name) {
    size_t length = strlen(name);
    if (length == 0 || length > MAX_NAME_LENGTH || name[0] == ' ' ||
        name[0] == '.' || name[length - 1] == ' ') {
        return false;
    }
    for (; *name != '\0'; ++name) {
        if (*name < ' ' || *name > '~' ||
            strchr("\\/:*?\"<>|", *name) != nullptr) {
            return false;
        }
    }
    return true;
}

void addSaveLine(std::string &text, const char *key, const char *value) {
    text.append(key).append("=").append(value).append("\n");
}

void addSaveNumber(std::string &text, const char *key, long long value) {
    char number[24];
    snprintf(number, sizeof(number), "%lld", value);
    addSaveLine(text, key, number);
}

// Items are saved by name, so the CSV files can be reordered or added to.
std::string buildSaveText() {
    std::string text;
    addSaveLine(text, "name", game.characterName);
    addSaveLine(text, "type", game.playerName);
    addSaveNumber(text, "hp", game.playerHp);
    addSaveNumber(text, "maxhp", game.playerStartingHp);
    addSaveNumber(text, "xp", game.xp);
    addSaveNumber(text, "gold", game.gold);
    for (uint8_t skill = 0; skill < SKILL_COUNT; ++skill) {
        addSaveNumber(text, SKILL_NAMES[skill], game.skills[skill]);
    }
    if (game.weapon != NO_ITEM) {
        addSaveLine(text, "weapon", items[game.weapon].name);
    }
    if (game.armor != NO_ITEM) {
        addSaveLine(text, "armor", items[game.armor].name);
    }
    for (uint8_t index = 0; index < itemCount; ++index) {
        if (game.owned[index] > 0) {
            char value[48];
            snprintf(value, sizeof(value), "%u %s",
                static_cast<unsigned>(game.owned[index]), items[index].name);
            addSaveLine(text, "item", value);
        }
    }
    return text;
}

// The new file is written and checked before the old one is removed, so a full
// card or a failed write does not lose the previous save.
bool writeSaveFile(const std::string &text, const std::string &path) {
    if (!SD.exists(SAVE_DIRECTORY) && !SD.mkdir(SAVE_DIRECTORY)) {
        return false;
    }
    File file = SD.open(SAVE_TEMP_PATH, FILE_WRITE);
    if (!file) {
        return false;
    }
    file.write(reinterpret_cast<const uint8_t *>(text.data()), text.size());
    file.close();
    file = SD.open(SAVE_TEMP_PATH, FILE_READ);
    bool written = file && file.size() == text.size();
    if (file) {
        file.close();
    }
    if (!written) {
        SD.remove(SAVE_TEMP_PATH);
        return false;
    }
    if (SD.exists(path.c_str()) && !SD.remove(path.c_str())) {
        return false;
    }
    return SD.rename(SAVE_TEMP_PATH, path.c_str());
}

void saveGame() {
    std::string text = buildSaveText();
    std::string path = std::string(SAVE_DIRECTORY) + "/" +
        game.characterName + SAVE_EXTENSION;
    stopAnimation();
    bool saved = withSdCard([&]() { return writeSaveFile(text, path); });
    Serial.printf("Save %s: %s\n", path.c_str(), saved ? "ok" : "failed");

    // Shown in place of the title until another screen is opened
    char message[48];
    snprintf(message, sizeof(message), saved ? "Saved as %s%s"
        : "Not saved. Check the SD card", game.characterName, SAVE_EXTENSION);
    tft.fillRect(0, 0, SCREEN_WIDTH, 26, SCREEN_BACKGROUND);
    drawCenteredText(message, 10, 1, saved ? ILI9341_YELLOW : ILI9341_RED);
    playAnimation(game.playerIndex, Action::Default, EXPLORE_IMAGE, true);
}

// Reads the text of a save file, changing it in the process. Returns false if
// the character cannot be played.
bool parseSaveText(char *text, GameState &loaded) {
    loaded.weapon = NO_ITEM;
    loaded.armor = NO_ITEM;
    loaded.playerIndex = NO_CHARACTER;
    loaded.monsterIndex = NO_CHARACTER;
    char *position = nullptr;
    for (char *line = strtok_r(text, "\r\n", &position); line != nullptr;
        line = strtok_r(nullptr, "\r\n", &position)) {
        char *value = strchr(line, '=');
        if (value == nullptr) {
            continue;
        }
        *value++ = '\0';
        value = trimText(value);
        const char *key = trimText(line);
        int skill = findSkill(key);
        if (skill >= 0) {
            loaded.skills[skill] = constrain(atoi(value), -MAX_SKILL,
                MAX_SKILL);
        } else if (strcasecmp(key, "name") == 0) {
            if (!isValidName(value)) {
                return false;
            }
            snprintf(loaded.characterName, sizeof(loaded.characterName),
                "%s", value);
        } else if (strcasecmp(key, "type") == 0) {
            loaded.playerIndex = findCharacter(value);
        } else if (strcasecmp(key, "hp") == 0) {
            loaded.playerHp = std::min<uint32_t>(255, parseNumber(value));
        } else if (strcasecmp(key, "maxhp") == 0) {
            loaded.playerStartingHp =
                std::min<uint32_t>(255, parseNumber(value));
        } else if (strcasecmp(key, "xp") == 0) {
            loaded.xp = std::min(MAX_XP, parseNumber(value));
        } else if (strcasecmp(key, "gold") == 0) {
            loaded.gold = parseNumber(value);
        } else if (strcasecmp(key, "weapon") == 0) {
            loaded.weapon = findItem(value);
        } else if (strcasecmp(key, "armor") == 0) {
            loaded.armor = findItem(value);
        } else if (strcasecmp(key, "item") == 0) {
            char *name = nullptr;
            unsigned long count = strtoul(value, &name, 10);
            name = trimText(name);
            uint8_t index = findItem(name);
            if (index == NO_ITEM) {
                Serial.printf("Load: no item or spell named %s\n", name);
                continue;
            }
            loaded.owned[index] = std::min<unsigned long>(count,
                items[index].isSpell ? 1 : MAX_OWNED);
        }
    }
    if (loaded.characterName[0] == '\0' ||
        loaded.playerIndex == NO_CHARACTER || loaded.playerHp == 0 ||
        loaded.playerHp > loaded.playerStartingHp) {
        return false;
    }
    snprintf(loaded.playerName, sizeof(loaded.playerName), "%s",
        characters[loaded.playerIndex].name);
    if (loaded.weapon != NO_ITEM && (loaded.owned[loaded.weapon] == 0 ||
            items[loaded.weapon].dieSides == 0)) {
        loaded.weapon = NO_ITEM;
    }
    if (loaded.armor != NO_ITEM && (loaded.owned[loaded.armor] == 0 ||
            items[loaded.armor].armor == 0)) {
        loaded.armor = NO_ITEM;
    }
    return true;
}

bool readSaveFile(const std::string &path, std::string &text) {
    File file = SD.open(path.c_str(), FILE_READ);
    if (!file) {
        return false;
    }
    text.assign(std::min<size_t>(file.size(), MAX_SAVE_SIZE), '\0');
    bool complete = text.empty() ||
        static_cast<size_t>(file.read(reinterpret_cast<uint8_t *>(&text[0]),
            text.size())) == text.size();
    file.close();
    return complete;
}

bool listSaveFiles() {
    saveFiles.clear();
    if (!SD.exists(SAVE_DIRECTORY)) {
        return true;  // nothing has been saved yet
    }
    File directory = SD.open(SAVE_DIRECTORY);
    if (!directory) {
        return false;
    }
    for (File file = directory.openNextFile(); file;
        file = directory.openNextFile()) {
        const char *slash = strrchr(file.name(), '/');
        const char *name = slash == nullptr ? file.name() : slash + 1;
        const char *extension = strrchr(name, '.');
        if (!file.isDirectory() && name[0] != '.' && extension != nullptr &&
            strcasecmp(extension, SAVE_EXTENSION) == 0) {
            saveFiles.push_back(name);
        }
        file.close();
    }
    directory.close();
    std::sort(saveFiles.begin(), saveFiles.end(),
        [](const std::string &first, const std::string &second) {
            return strcasecmp(first.c_str(), second.c_str()) < 0;
        });
    return true;
}

void openLoadScreen() {
    loadMessage[0] = '\0';
    firstSaveRow = 0;
    sdCardMounted = false;  // the card may have been swapped, so mount it now
    if (!withSdCard(listSaveFiles)) {
        saveFiles.clear();
        snprintf(loadMessage, sizeof(loadMessage), "Cannot read the SD card");
    } else if (saveFiles.empty()) {
        snprintf(loadMessage, sizeof(loadMessage), "No saved games found");
    }
    game.screen = Screen::LoadGame;
    drawCurrentScreen();
}

const Button LOAD_CANCEL = {4, 207, 98, 30};
const Button LOAD_UP = {284, 32, 32, 78};
const Button LOAD_DOWN = {284, 113, 32, 78};

void drawLoadScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("LOAD GAME", 8, 2, ILI9341_WHITE);
    tft.setTextSize(1);
    for (uint8_t row = 0; row < SAVE_ROWS &&
        firstSaveRow + row < saveFiles.size(); ++row) {
        const std::string &file = saveFiles[firstSaveRow + row];
        int y = STORE_LIST_Y + row * STORE_ROW_HEIGHT;
        tft.fillRect(4, y, STORE_LIST_WIDTH, STORE_ROW_HEIGHT - 2,
            PANEL_BACKGROUND);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(10, y + 7);
        tft.printf("%.44s",
            file.substr(0, file.size() - strlen(SAVE_EXTENSION)).c_str());
    }
    if (saveFiles.size() > SAVE_ROWS) {
        drawButton(LOAD_UP, "UP", PANEL_BACKGROUND,
            firstSaveRow > 0 ? ILI9341_WHITE : DISABLED_GREY);
        drawButton(LOAD_DOWN, "DOWN", PANEL_BACKGROUND,
            firstSaveRow + SAVE_ROWS < saveFiles.size()
                ? ILI9341_WHITE : DISABLED_GREY);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(230, 218);
        tft.printf("Page %u of %u",
            static_cast<unsigned>(firstSaveRow / SAVE_ROWS + 1),
            static_cast<unsigned>((saveFiles.size() - 1) / SAVE_ROWS + 1));
    }
    if (saveFiles.empty()) {
        drawCenteredText(loadMessage, 100, 1, ILI9341_WHITE);
    } else {
        drawCenteredText(loadMessage, 195, 1, ILI9341_YELLOW);
    }
    drawButton(LOAD_CANCEL, "CANCEL", PLAYER_GREEN, ILI9341_BLACK);
}

void loadGame(const std::string &fileName) {
    std::string path = std::string(SAVE_DIRECTORY) + "/" + fileName;
    std::string text;
    GameState loaded = {};
    if (!withSdCard([&]() { return readSaveFile(path, text); })) {
        snprintf(loadMessage, sizeof(loadMessage),
            "Cannot read this file from the SD card");
    } else if (!parseSaveText(&text[0], loaded)) {
        snprintf(loadMessage, sizeof(loadMessage),
            "This is not a working saved game");
    } else {
        game = loaded;
        game.screen = Screen::Explore;
        std::vector<std::string>().swap(saveFiles);  // frees the memory
    }
    drawCurrentScreen();
}

void handleLoadTouch(int x, int y) {
    if (pointInButton(x, y, LOAD_CANCEL)) {
        game.screen = Screen::CharacterSelection;
        drawCurrentScreen();
    } else if (pointInButton(x, y, LOAD_UP)) {
        if (firstSaveRow > 0) {
            firstSaveRow -= SAVE_ROWS;
            loadMessage[0] = '\0';
            drawCurrentScreen();
        }
    } else if (pointInButton(x, y, LOAD_DOWN)) {
        if (firstSaveRow + SAVE_ROWS < saveFiles.size()) {
            firstSaveRow += SAVE_ROWS;
            loadMessage[0] = '\0';
            drawCurrentScreen();
        }
    } else if (x < 4 + STORE_LIST_WIDTH && y >= STORE_LIST_Y &&
        y < STORE_LIST_Y + SAVE_ROWS * STORE_ROW_HEIGHT) {
        size_t position = firstSaveRow +
            (y - STORE_LIST_Y) / STORE_ROW_HEIGHT;
        if (position < saveFiles.size()) {
            loadGame(std::string(saveFiles[position]));
        }
    }
}

// ---------------------------------------------------------------------------
// List of image problems, shown at startup if there are any
// ---------------------------------------------------------------------------

const Button PROBLEMS_OK = {4, 207, 98, 30};
const Button PROBLEMS_MORE = {218, 207, 98, 30};
size_t firstProblem = 0;

void drawImageProblemsScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("CHECK IMAGES", 4, 2, ILI9341_YELLOW);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_WHITE);
    for (size_t row = 0; row < PROBLEM_ROWS &&
        firstProblem + row < imageProblems.size(); ++row) {
        tft.setCursor(8, 26 + row * 12);
        tft.printf("%.51s", imageProblems[firstProblem + row].c_str());
    }
    drawButton(PROBLEMS_OK, "OK", PLAYER_GREEN, ILI9341_BLACK);
    if (imageProblems.size() > PROBLEM_ROWS) {
        char text[32];
        snprintf(text, sizeof(text), "Page %u of %u",
            static_cast<unsigned>(firstProblem / PROBLEM_ROWS + 1),
            static_cast<unsigned>(
                (imageProblems.size() - 1) / PROBLEM_ROWS + 1));
        drawTextCenteredInCell(text, 102, 116, 218, 1, ILI9341_WHITE);
        drawButton(PROBLEMS_MORE, "MORE", PLAYER_GREEN, ILI9341_BLACK);
    }
}

void handleImageProblemsTouch(int x, int y) {
    if (pointInButton(x, y, PROBLEMS_OK)) {
        std::vector<std::string>().swap(imageProblems);  // frees the memory
        game.screen = Screen::CharacterSelection;
        drawCurrentScreen();
    } else if (pointInButton(x, y, PROBLEMS_MORE) &&
        imageProblems.size() > PROBLEM_ROWS) {
        firstProblem += PROBLEM_ROWS;
        if (firstProblem >= imageProblems.size()) {
            firstProblem = 0;
        }
        drawCurrentScreen();
    }
}

// ---------------------------------------------------------------------------
// Character name screen, with the keyboard used by wifi-login
// ---------------------------------------------------------------------------

const Button NAME_BACK = {248, 2, 68, 26};
CydKbState keyboard;
uint32_t lastKeyTouch = 0;

// Shows the message, if there is one, in place of the name.
void drawNameBox(const char *message) {
    tft.fillRect(8, 36, 304, 26, SCREEN_BACKGROUND);
    tft.drawRect(8, 36, 304, 26, ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(14, 45);
    tft.print("Name:");
    if (message != nullptr) {
        tft.setTextColor(ILI9341_RED);
        tft.setCursor(54, 45);
        tft.print(message);
    } else {
        tft.setTextSize(2);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(54, 41);
        tft.print(cydKeyboardBuffer);
    }
}

void drawNameScreen() {
    tft.fillScreen(ILI9341_BLACK);
    char title[NAME_BUFFER_SIZE + 12];
    snprintf(title, sizeof(title), "Name your %s", game.playerName);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(8, 8);
    tft.print(title);
    drawButton(NAME_BACK, "BACK", PLAYER_GREEN, ILI9341_BLACK);
    cydKeyboardBegin(tft, ts, keyboard, 0, 66, 320, 174);
    drawNameBox(nullptr);
    // The finger that chose the character must not press a key as well
    keyboard.wasTouched = true;
    lastKeyTouch = millis();
}

void leaveNameScreen(Screen screen) {
    touchWasDown = true;  // wait for the finger to lift
    lastTouchTime = millis();
    game.screen = screen;
    drawCurrentScreen();
}

void updateNameScreen() {
    if (ts.touched()) {
        lastKeyTouch = millis();
        int x = 0;
        int y = 0;
        readTouchPosition(x, y);
        if (!keyboard.wasTouched && pointInButton(x, y, NAME_BACK)) {
            leaveNameScreen(Screen::CharacterSelection);
            return;
        }
    }
    size_t oldLength = strlen(cydKeyboardBuffer);
    bool okPressed = cydKeyboardUpdate(tft, ts, keyboard) == 1;
    if (!keyboard.wasTouched && millis() - lastKeyTouch < KEY_RELEASE_MS) {
        keyboard.wasTouched = true;
    }

    if (okPressed) {
        char *name = trimText(cydKeyboardBuffer);
        if (!isValidName(name)) {
            cydKeyboardBuffer[0] = '\0';
            drawNameBox("Type a name first");
            return;
        }
        snprintf(game.characterName, sizeof(game.characterName), "%s", name);
        leaveNameScreen(Screen::Explore);
        return;
    }
    size_t length = strlen(cydKeyboardBuffer);
    if (length == oldLength) {
        return;
    }
    const char *message = nullptr;
    if (length > MAX_NAME_LENGTH) {
        cydKeyboardBuffer[MAX_NAME_LENGTH] = '\0';
    } else if (length > oldLength && cydKeyboardBuffer[length - 1] == '*') {
        cydKeyboardBuffer[length - 1] = '\0';
        message = "A name cannot contain *";
    }
    drawNameBox(message);
}

void handleTouch() {
    if (!ts.touched()) {
        touchWasDown = false;
        return;
    }
    if (touchWasDown || millis() - lastTouchTime < TOUCH_DEBOUNCE_MS) {
        return;
    }
    touchWasDown = true;
    lastTouchTime = millis();

    int x = 0;
    int y = 0;
    readTouchPosition(x, y);
    switch (game.screen) {
        case Screen::ImageProblems:
            handleImageProblemsTouch(x, y);
            break;
        case Screen::CharacterSelection:
            handleCharacterSelectionTouch(x, y);
            break;
        case Screen::LoadGame:
            handleLoadTouch(x, y);
            break;
        case Screen::NameEntry:
            break;  // handled by updateNameScreen()
        case Screen::Explore:
            handleExploreTouch(x, y);
            break;
        case Screen::Store:
            handleStoreTouch(x, y);
            break;
        case Screen::Profile:
            handleProfileTouch(x, y);
            break;
        case Screen::Combat:
            handleCombatTouch(x, y);
            break;
        case Screen::Picker:
            handlePickerTouch(x, y);
            break;
        case Screen::Training:
            handleTrainingTouch(x, y);
            break;
        case Screen::GameOver:
            handleGameOverTouch(x, y);
            break;
    }
}

// Turns go on when their animation has finished. The other messages are for
// reading, so they stay until a tap or COMBAT_MESSAGE_DURATION_MS.
void updateCombat() {
    if (game.screen != Screen::Combat ||
        game.combatStep == CombatStep::Choosing) {
        return;
    }
    bool forReading = game.combatStep == CombatStep::Notice ||
        game.combatStep == CombatStep::PlayerWins;
    if (forReading ? millis() - game.combatStepStartedAt >=
            COMBAT_MESSAGE_DURATION_MS : playback.finished) {
        nextCombatStep();
    }
}

} // namespace

void setup() {
    setup_display();
    setup_touch();
    if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
        cydReturnToMenu();
        return;
    }
    game.playerIndex = NO_CHARACTER;
    game.monsterIndex = NO_CHARACTER;
    loadItems();
    loadSpells();
    loadCharacters();
    loadMonsters();

    gifDecoder.begin(LITTLE_ENDIAN_PIXELS);
    imageCanvas = static_cast<uint16_t *>(
        malloc(IMAGE_SIZE * IMAGE_SIZE * sizeof(uint16_t)));
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("Checking images...", 112, 1, ILI9341_WHITE);
    findImages();
    game.screen = imageProblems.empty()
        ? Screen::CharacterSelection : Screen::ImageProblems;
    drawCurrentScreen();
}

void loop() {
    updateAnimation();
    updateCombat();
    if (game.screen == Screen::NameEntry) {
        updateNameScreen();
    } else {
        handleTouch();
    }
    delay(10);
}

