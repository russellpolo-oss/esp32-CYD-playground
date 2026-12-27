#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_stats.cpp"
#include "fwd_art.h"

#include <algorithm>
#include <ctype.h>
#include <esp_system.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// CYD Application Package Information
#define CYD_APP_NAME       "Fighter Wizard Thief"
#define CYD_APP_VERSION    "1.0.0"
#define CYD_APP_ICON       "art/unknown.jpg"
#define CYD_APP_ID "fwd_battle"


namespace {

const uint8_t NO_CHARACTER = 0xFF;
const size_t NAME_BUFFER_SIZE = 24;
const size_t MESSAGE_BUFFER_SIZE = 128;
const uint16_t SCREEN_BACKGROUND = 0x0841;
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
const uint8_t MAX_MONSTERS = 24;
const uint8_t MAX_DROPS = 6;
const uint8_t HIT_DIE_SIDES = 20;
const uint8_t PLAYER_BASE_ARMOR = 10;  // armor class with no armor on
const int THEFT_TARGET = 10;           // a theft must roll more than this
const bool POTION_USES_TURN = true;    // the monster attacks after a potion
const size_t CSV_MAX_FIELDS = 10;
const size_t CSV_FIELD_SIZE = 100;
const uint8_t STORE_ROWS = 5;
const uint8_t STORE_ROW_HEIGHT = 23;
const uint8_t STORE_LIST_Y = 32;
const uint16_t STORE_LIST_WIDTH = 276;
const size_t STORE_LINE_CHARS = 50;
const char SPELL_CASTER[] = "Wizard";  // the only character sold spells
const uint8_t PROFILE_ROWS = 5;
const uint8_t PROFILE_PAGE_SIZE = PROFILE_ROWS * 2;
const uint8_t SKILL_COUNT = 3;
const uint8_t SKILL_MAGIC = 0;
const uint8_t SKILL_THEFT = 1;
const uint8_t SKILL_FIGHTING = 2;
const char *const SKILL_NAMES[SKILL_COUNT] = {"Magic", "Theft", "Fighting"};

enum class Screen : uint8_t {
    CharacterSelection,
    Explore,
    Store,
    Profile,
    Combat,
    Picker,
    GameOver
};

struct CharacterMetadata {
    bool player;
    const char *nameInFlash;
    uint8_t startingHp;
    uint16_t width;
    uint16_t height;
    const uint16_t *bitmap;
};

struct Button {
    int x;
    int y;
    int width;
    int height;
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
    bool isSpell;         // known or not known, and can never be sold
};

enum class StoreTab : uint8_t {
    Items,
    Spells,
    Owned,
    Weapons,  // these two are the lists opened during a battle
    Potions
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
    uint8_t artIndex;     // NO_CHARACTER = no image yet
    uint16_t frequency;   // chance compared with the other monsters
    uint32_t gold;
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
    char playerName[NAME_BUFFER_SIZE];
    char monsterName[NAME_BUFFER_SIZE];
    char combatMessage[MESSAGE_BUFFER_SIZE];
    uint32_t combatMessageStartedAt;
    bool combatMessageActive;
    bool counterattackPending;
    bool transitionPending;
    Screen transitionTarget;
    uint32_t gold;
    uint32_t monsterGold;
    uint8_t owned[MAX_ITEMS];  // how many of each item the player has
    uint8_t weapon;
    uint8_t armor;
    int8_t skills[SKILL_COUNT];  // same order as SKILL_NAMES
};

GameState game = {};
StoreState store = {};
StoreItem items[MAX_ITEMS];
uint8_t itemCount = 0;
uint8_t profilePage = 0;
uint8_t playableIndices[FWD_COUNT];
Monster monsters[MAX_MONSTERS];
uint8_t playableCount = 0;
uint8_t monsterCount = 0;
bool touchWasDown = false;
uint32_t lastTouchTime = 0;
uint16_t bitmapRow[SCREEN_WIDTH];

CharacterMetadata readCharacterMetadata(uint8_t index) {
    const CharacterItem *item = &fwd_character[index];
    CharacterMetadata metadata;
    metadata.player = pgm_read_byte(&item->player) != 0;
    metadata.nameInFlash = reinterpret_cast<const char *>(
        pgm_read_ptr(&item->name));
    metadata.startingHp = pgm_read_byte(&item->starting_hp);
    metadata.width = pgm_read_word(&item->width);
    metadata.height = pgm_read_word(&item->height);
    metadata.bitmap = reinterpret_cast<const uint16_t *>(
        pgm_read_ptr(&item->bitmap));
    return metadata;
}

void copyCharacterName(uint8_t index, char *destination, size_t capacity) {
    if (capacity == 0) {
        return;
    }

    CharacterMetadata metadata = readCharacterMetadata(index);
    size_t position = 0;
    while (position + 1 < capacity) {
        char character = static_cast<char>(
            pgm_read_byte(metadata.nameInFlash + position));
        destination[position++] = character;
        if (character == '\0') {
            return;
        }
    }
    destination[capacity - 1] = '\0';
}

void collectCharacterIndices() {
    playableCount = 0;
    for (uint8_t index = 0; index < FWD_COUNT; ++index) {
        CharacterMetadata metadata = readCharacterMetadata(index);
        if (metadata.player) {
            playableIndices[playableCount++] = index;
        }
    }
}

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
        // Name, Description, Healing, Armor, Damage, Price, Special Store
        StoreItem &item = items[itemCount++];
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
        item.isSpell = false;
    }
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
        // The special feature is only shown; its effect is not implemented
        snprintf(spell.description, sizeof(spell.description), "%s",
            csvRow.fields[3]);
        spell.soldInStore = spell.price > 0;
        spell.isSpell = true;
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
            for (uint8_t skill = 0; skill < SKILL_COUNT; ++skill) {
                if (strcasecmp(name, SKILL_NAMES[skill]) == 0) {
                    game.skills[skill] = constrain(value, -99, 99);
                    known = true;
                }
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

// Starting HP from characters.csv. The value stored with the artwork is only
// used if the character has no valid HP there.
uint8_t characterStartingHp(uint8_t index) {
    char name[NAME_BUFFER_SIZE];
    copyCharacterName(index, name, sizeof(name));
    uint32_t hp = 0;
    if (findCsvRow(charactersCsvStart, charactersCsvEnd, name, csvRow)) {
        hp = std::min<uint32_t>(255, parseNumber(csvRow.fields[2]));
    }
    return hp > 0 ? hp : readCharacterMetadata(index).startingHp;
}

uint8_t findMonsterArt(const char *name) {
    char artName[NAME_BUFFER_SIZE];
    for (uint8_t index = 0; index < FWD_COUNT; ++index) {
        copyCharacterName(index, artName, sizeof(artName));
        if (!readCharacterMetadata(index).player &&
            strcasecmp(artName, name) == 0) {
            return index;
        }
    }
    return NO_CHARACTER;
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
        monster.frequency =
            std::min<uint32_t>(1000, parseNumber(csvRow.fields[9]));
        monster.artIndex = findMonsterArt(monster.name);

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

void fitImageDimensions(const CharacterMetadata &metadata, int maxWidth,
    int maxHeight, int &drawWidth, int &drawHeight) {
    if (metadata.width == 0 || metadata.height == 0) {
        drawWidth = 0;
        drawHeight = 0;
        return;
    }

    if (maxWidth * metadata.height <= maxHeight * metadata.width) {
        drawWidth = maxWidth;
        drawHeight = std::max(1, static_cast<int>(
            metadata.height * maxWidth / metadata.width));
    } else {
        drawHeight = maxHeight;
        drawWidth = std::max(1, static_cast<int>(
            metadata.width * maxHeight / metadata.height));
    }
}

void drawScaledBitmap(const CharacterMetadata &metadata, int x, int y,
    int drawWidth, int drawHeight) {
    for (int outputY = 0; outputY < drawHeight; ++outputY) {
        int sourceY = outputY * metadata.height / drawHeight;
        int outputX = 0;
        while (outputX < drawWidth) {
            int sourceX = outputX * metadata.width / drawWidth;
            uint16_t color = pgm_read_word(
                metadata.bitmap +
                static_cast<size_t>(sourceY) * metadata.width + sourceX);
            if (color == TRANSPARENT) {
                ++outputX;
                continue;
            }

            int runStart = outputX;
            int runLength = 0;
            while (outputX < drawWidth && runLength < SCREEN_WIDTH) {
                sourceX = outputX * metadata.width / drawWidth;
                color = pgm_read_word(
                    metadata.bitmap +
                    static_cast<size_t>(sourceY) * metadata.width + sourceX);
                if (color == TRANSPARENT) {
                    break;
                }
                bitmapRow[runLength++] = color;
                ++outputX;
            }
            tft.drawRGBBitmap(x + runStart, y + outputY, bitmapRow,
                runLength, 1);
        }
    }
}

void drawCharacterInArea(uint8_t index, int x, int y, int maxWidth,
    int maxHeight) {
    CharacterMetadata metadata = readCharacterMetadata(index);
    int drawWidth = 0;
    int drawHeight = 0;
    fitImageDimensions(metadata, maxWidth, maxHeight, drawWidth, drawHeight);
    if (drawWidth == 0 || drawHeight == 0) {
        return;
    }
    int drawX = x + (maxWidth - drawWidth) / 2;
    int drawY = y + (maxHeight - drawHeight) / 2;
    drawScaledBitmap(metadata, drawX, drawY, drawWidth, drawHeight);
}

void drawButton(const Button &button, const char *label, uint16_t fillColor,
    uint16_t textColor) {
    tft.fillRect(button.x, button.y, button.width, button.height, fillColor);
    tft.drawRect(button.x, button.y, button.width, button.height, textColor);
    drawTextCenteredInCell(label, button.x, button.width,
        button.y + (button.height - 8) / 2, 1, textColor);
}

Button exploreButton() {
    Button button = {8, 198, 96, 30};
    return button;
}

Button shopButton() {
    Button button = {112, 198, 96, 30};
    return button;
}

Button profileButton() {
    Button button = {216, 198, 96, 30};
    return button;
}

const Button ATTACK_BUTTON = {6, 160, 100, 34};
const Button WEAPON_BUTTON = {110, 160, 100, 34};
const Button POTION_BUTTON = {214, 160, 100, 34};
const Button ROB_BUTTON = {58, 200, 100, 34};
const Button RUN_BUTTON = {162, 200, 100, 34};

Button playAgainButton() {
    Button button = {80, 177, 160, 34};
    return button;
}

bool pointInButton(int x, int y, const Button &button) {
    return x >= button.x && x < button.x + button.width &&
        y >= button.y && y < button.y + button.height;
}

void drawCharacterSelectionScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("CHOOSE A CHARACTER", 8, 2, ILI9341_WHITE);

    if (playableCount == 0) {
        drawCenteredText("NO PLAYABLE CHARACTERS", 100, 1, ILI9341_RED);
        return;
    }

    int cellWidth = SCREEN_WIDTH / playableCount;
    for (uint8_t slot = 0; slot < playableCount; ++slot) {
        int cellLeft = slot * cellWidth;
        int cellRight = (slot + 1) * cellWidth;
        int actualWidth = cellRight - cellLeft;
        int cardLeft = cellLeft + 4;
        int cardWidth = actualWidth - 8;
        tft.drawRect(cardLeft, 30, cardWidth, 171, ACCENT_CYAN);
        drawCharacterInArea(playableIndices[slot], cardLeft + 3, 36,
            cardWidth - 6, 116);

        char name[NAME_BUFFER_SIZE];
        copyCharacterName(playableIndices[slot], name, sizeof(name));
        drawTextCenteredInCell(name, cardLeft, cardWidth, 157, 1,
            ILI9341_WHITE);

        char hpText[12];
        snprintf(hpText, sizeof(hpText), "%u HP",
            static_cast<unsigned>(
                characterStartingHp(playableIndices[slot])));
        drawTextCenteredInCell(hpText, cardLeft, cardWidth, 174, 1,
            ILI9341_WHITE);
    }
    drawCenteredText("Tap a character to begin", 218, 1, ILI9341_WHITE);
}

void drawExploreScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("EXPLORE / SHOP", 10, 2, ILI9341_WHITE);
    tft.drawRect(76, 35, 168, 150, ACCENT_CYAN);
    drawCharacterInArea(game.playerIndex, 84, 40, 152, 132);
    drawTextCenteredInCell(game.playerName, 76, 168, 153, 2,
        ILI9341_WHITE);

    char hpText[32];
    snprintf(hpText, sizeof(hpText), "HP %u / %u   Gold %lu",
        static_cast<unsigned>(game.playerHp),
        static_cast<unsigned>(game.playerStartingHp),
        static_cast<unsigned long>(game.gold));
    drawTextCenteredInCell(hpText, 76, 168, 176, 1, ILI9341_WHITE);

    drawButton(exploreButton(), "EXPLORE", PLAYER_GREEN, ILI9341_BLACK);
    drawButton(shopButton(), "SHOP", PLAYER_GREEN, ILI9341_BLACK);
    drawButton(profileButton(), "PROFILE", PLAYER_GREEN, ILI9341_BLACK);
}

uint16_t hpColor(uint8_t currentHp, uint8_t startingHp) {
    if (startingHp == 0 ||
        static_cast<uint16_t>(currentHp) * 100 <=
            static_cast<uint16_t>(startingHp) * 40) {
        return ILI9341_RED;
    }
    return ILI9341_WHITE;
}

void drawHpIndicator(bool isPlayer, uint8_t currentHp, uint8_t startingHp) {
    uint16_t color = hpColor(currentHp, startingHp);
    char hpText[12];
    snprintf(hpText, sizeof(hpText), "%u HP",
        static_cast<unsigned>(currentHp));
    tft.setTextSize(2);
    tft.setTextColor(color);
    int textWidth = static_cast<int>(strlen(hpText)) * 12;
    int textX = isPlayer ? 8 : SCREEN_WIDTH - textWidth - 8;
    tft.setCursor(textX, 5);
    tft.print(hpText);

    if (currentHp == 0 || startingHp == 0) {
        return;
    }

    int lineLength = static_cast<int>(currentHp) * HP_BAR_HEIGHT /
        startingHp;
    int lineX = isPlayer ? 2 : SCREEN_WIDTH - 5;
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
    char text[64];
    if (game.weapon == NO_ITEM) {
        formatDamage(damage, sizeof(damage), UNARMED_DIE_SIDES, 0);
    } else {
        formatDamage(damage, sizeof(damage), items[game.weapon].dieSides,
            items[game.weapon].damageBonus);
    }
    bool spell = game.weapon != NO_ITEM && items[game.weapon].isSpell;
    snprintf(text, sizeof(text), "%s: %s (%s)", spell ? "Spell" : "Weapon",
        game.weapon == NO_ITEM ? "none" : items[game.weapon].name, damage);
    drawCenteredText(text, 146, 1, ACCENT_CYAN);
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

void drawCombatScreen() {
    const Monster &monster = monsters[game.monsterIndex];
    tft.fillScreen(SCREEN_BACKGROUND);
    drawHpIndicator(true, game.playerHp, game.playerStartingHp);
    drawHpIndicator(false, game.monsterHp, game.monsterStartingHp);

    drawCharacterInArea(game.playerIndex, 20, 26, 130, 102);
    if (monster.artIndex == NO_CHARACTER) {
        tft.drawRect(176, 30, 118, 94, DISABLED_GREY);
        drawTextCenteredInCell("no image yet", 176, 118, 73, 1,
            ILI9341_WHITE);
    } else {
        drawCharacterInArea(monster.artIndex, 170, 26, 130, 102);
    }
    drawTextCenteredInCell(game.playerName, 8, 154, 132, 1, ILI9341_WHITE);
    drawTextCenteredInCell(game.monsterName, 158, 154, 132, 1,
        ILI9341_WHITE);
    drawCurrentWeapon();

    if (game.combatMessageActive) {
        drawCombatMessage();
        return;
    }
    drawButton(ATTACK_BUTTON, "ATTACK", 0xA145, ILI9341_WHITE);
    drawButton(WEAPON_BUTTON, "CHANGE WEAPON", 0xA145, ILI9341_WHITE);
    drawButton(POTION_BUTTON, "USE POTION", 0xA145, ILI9341_WHITE);
    drawButton(ROB_BUTTON, "ROB", 0xA145, ILI9341_WHITE);
    drawButton(RUN_BUTTON, "RUN", 0xA145, ILI9341_WHITE);
}

void drawGameOverScreen() {
    tft.fillScreen(SCREEN_BACKGROUND);
    drawCenteredText("GAME OVER", 24, 3, ILI9341_RED);
    drawTextCenteredInCell(game.playerName, 16, SCREEN_WIDTH - 32, 82, 2,
        ILI9341_WHITE);
    drawCenteredText("was defeated by", 112, 1, ILI9341_WHITE);
    drawTextCenteredInCell(game.monsterName, 16, SCREEN_WIDTH - 32, 136, 2,
        ILI9341_WHITE);
    drawButton(playAgainButton(), "PLAY AGAIN", PLAYER_GREEN,
        ILI9341_BLACK);
}

void drawStoreScreen();
void drawProfileScreen();
void drawPickerScreen();

void drawCurrentScreen() {
    switch (game.screen) {
        case Screen::CharacterSelection:
            drawCharacterSelectionScreen();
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
        case Screen::GameOver:
            drawGameOverScreen();
            break;
    }
}

uint32_t randomBelow(uint32_t upperExclusive) {
    uint32_t threshold = (0U - upperExclusive) % upperExclusive;
    uint32_t value;
    do {
        value = esp_random();
    } while (value < threshold);
    return value % upperExclusive;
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
    return game.skills[spell ? SKILL_MAGIC : SKILL_FIGHTING];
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

void showCombatMessage(const char *message, bool counterattackPending,
    bool transitionPending, Screen transitionTarget) {
    snprintf(game.combatMessage, sizeof(game.combatMessage), "%s", message);
    game.combatMessageStartedAt = millis();
    game.combatMessageActive = true;
    game.counterattackPending = counterattackPending;
    game.transitionPending = transitionPending;
    game.transitionTarget = transitionTarget;
    drawCombatScreen();
}

void performMonsterCounterattack();
void dismissCombatMessage();

// Gives the player the monster's gold and one of the items it can drop.
void defeatMonster() {
    const Monster &monster = monsters[game.monsterIndex];
    char message[MESSAGE_BUFFER_SIZE];
    int length = snprintf(message, sizeof(message), "%s defeated!",
        game.monsterName);
    if (game.monsterGold > 0) {
        game.gold += game.monsterGold;
        length += snprintf(message + length, sizeof(message) - length,
            "\nYou get %lu gold",
            static_cast<unsigned long>(game.monsterGold));
        game.monsterGold = 0;
    }
    if (monster.dropCount > 0) {
        uint8_t item = monster.drops[randomBelow(monster.dropCount)];
        if (game.owned[item] < MAX_OWNED) {
            ++game.owned[item];
        }
        snprintf(message + length, sizeof(message) - length,
            "\nIt dropped: %s", items[item].name);
    }
    showCombatMessage(message, false, true, Screen::Explore);
}

void performPlayerAttack() {
    char message[MESSAGE_BUFFER_SIZE];
    if (attackHits(playerHitBonus(), monsters[game.monsterIndex].armor)) {
        uint8_t damage = rollPlayerDamage();
        game.monsterHp = applyDamage(game.monsterHp, damage);
        if (game.monsterHp == 0) {
            defeatMonster();
            return;
        }
        snprintf(message, sizeof(message), "%s hits %s for %u HP!",
            game.playerName, game.monsterName,
            static_cast<unsigned>(damage));
    } else {
        snprintf(message, sizeof(message), "%s misses!", game.playerName);
    }
    showCombatMessage(message, true, false, Screen::Combat);
}

// Tries to steal half of the monster's gold. Either way the monster attacks.
void performTheft() {
    char message[MESSAGE_BUFFER_SIZE];
    if (game.monsterGold == 0) {
        snprintf(message, sizeof(message), "%s has no gold to steal",
            game.monsterName);
        showCombatMessage(message, false, false, Screen::Combat);
        return;
    }
    int roll = rollDie(HIT_DIE_SIDES);
    int skill = game.skills[SKILL_THEFT];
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
    showCombatMessage(message, true, false, Screen::Combat);
}

void performMonsterCounterattack() {
    const Monster &monster = monsters[game.monsterIndex];
    char message[MESSAGE_BUFFER_SIZE];
    if (attackHits(monster.attack, playerArmor())) {
        uint8_t damage = rollDamage(monster.dieSides, monster.damageBonus);
        game.playerHp = applyDamage(game.playerHp, damage);
        if (game.playerHp == 0) {
            snprintf(message, sizeof(message), "%s was defeated by %s!",
                game.playerName, game.monsterName);
            showCombatMessage(message, false, true, Screen::GameOver);
            return;
        }
        snprintf(message, sizeof(message), "%s hits %s for %u HP!",
            game.monsterName, game.playerName,
            static_cast<unsigned>(damage));
    } else {
        snprintf(message, sizeof(message), "%s misses!", game.monsterName);
    }
    showCombatMessage(message, false, false, Screen::Combat);
}

void dismissCombatMessage() {
    game.combatMessageActive = false;
    if (game.counterattackPending) {
        game.counterattackPending = false;
        performMonsterCounterattack();
        return;
    }
    if (game.transitionPending) {
        game.screen = game.transitionTarget;
        game.transitionPending = false;
        drawCurrentScreen();
        return;
    }
    drawCombatScreen();
}

// Picks a monster by frequency: one with frequency 50 is met ten times as
// often as one with frequency 5. The total does not have to be 100.
uint8_t chooseMonster() {
    uint32_t total = 0;
    for (uint8_t index = 0; index < monsterCount; ++index) {
        total += monsters[index].frequency;
    }
    if (total == 0) {
        return NO_CHARACTER;
    }
    uint32_t pick = randomBelow(total);
    uint8_t index = 0;
    while (pick >= monsters[index].frequency) {
        pick -= monsters[index].frequency;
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
    game.combatMessageActive = false;
    game.counterattackPending = false;
    game.transitionPending = false;
    game.screen = Screen::Combat;
    drawCurrentScreen();
}

void selectPlayerCharacter(uint8_t slot) {
    if (slot >= playableCount) {
        return;
    }
    game.playerIndex = playableIndices[slot];
    game.playerStartingHp = characterStartingHp(game.playerIndex);
    game.playerHp = game.playerStartingHp;
    copyCharacterName(game.playerIndex, game.playerName,
        sizeof(game.playerName));
    givePlayerStartingItems();
    game.screen = Screen::Explore;
    drawCurrentScreen();
}

void handleCharacterSelectionTouch(int x, int y) {
    if (playableCount == 0 || y < CHARACTER_CELL_TOP ||
        y >= CHARACTER_CELL_BOTTOM) {
        return;
    }
    uint8_t slot = static_cast<uint8_t>(
        x * playableCount / SCREEN_WIDTH);
    if (slot < playableCount) {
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
        case StoreTab::Weapons:
            return game.owned[index] > 0 && item.dieSides > 0;
        case StoreTab::Potions:
            return game.owned[index] > 0 && item.healing > 0;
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

void drawStoreTab(const Button &button, const char *label, StoreTab tab) {
    bool active = store.tab == tab;
    drawButton(button, label, active ? ACCENT_CYAN : PANEL_BACKGROUND,
        active ? ILI9341_BLACK : ILI9341_WHITE);
}

void drawStoreHeader() {
    tft.fillRect(0, 0, SCREEN_WIDTH, 30, SCREEN_BACKGROUND);
    drawStoreTab(BUY_TAB, "BUY", StoreTab::Items);
    drawStoreTab(OWNED_TAB, "MY ITEMS", StoreTab::Owned);
    if (playerCastsSpells()) {
        drawStoreTab(SPELLS_TAB, "SPELLS", StoreTab::Spells);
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

        char detail[24] = "";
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
    if (item.isSpell) {
        tft.print("Spells cannot be sold");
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
        drawButton(STORE_TRADE, "SELL",
            item.price > 0 ? PLAYER_GREEN : DISABLED_GREY,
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
                ? "Bought! Equip it in MY ITEMS" : "Bought!");
    }
    refreshStore();
}

void sellSelectedItem() {
    uint8_t index = store.selected;
    const StoreItem &item = items[index];
    if (item.isSpell) {
        return;
    }
    if (item.price == 0) {
        snprintf(store.message, sizeof(store.message),
            "The store will not buy this");
    } else {
        game.gold += item.price;
        if (--game.owned[index] == 0) {
            if (game.weapon == index) {
                game.weapon = NO_ITEM;
            }
            if (game.armor == index) {
                game.armor = NO_ITEM;
            }
        }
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
        : "USE POTION", 8, 2, ILI9341_WHITE);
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
    game.playerHp += healed;
    --game.owned[index];
    char message[MESSAGE_BUFFER_SIZE];
    snprintf(message, sizeof(message), "%s heals %u HP", game.playerName,
        static_cast<unsigned>(healed));
    game.screen = Screen::Combat;
    showCombatMessage(message, POTION_USES_TURN, false, Screen::Combat);
}

void handlePickerTouch(int x, int y) {
    uint8_t tapped = handleListTouch(x, y);
    if (tapped != NO_ITEM && store.tab == StoreTab::Potions) {
        drinkPotion(tapped);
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
    int y = 32 + row * 16;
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
    tft.drawRect(4, 28, 108, 96, ACCENT_CYAN);
    drawCharacterInArea(game.playerIndex, 8, 32, 100, 88);

    char value[24];
    drawProfileLine(0, "Type", game.playerName, ILI9341_WHITE);
    snprintf(value, sizeof(value), "%u / %u",
        static_cast<unsigned>(game.playerHp),
        static_cast<unsigned>(game.playerStartingHp));
    drawProfileLine(1, "HP", value,
        hpColor(game.playerHp, game.playerStartingHp));
    snprintf(value, sizeof(value), "%lu",
        static_cast<unsigned long>(game.gold));
    drawProfileLine(2, "Gold", value, ILI9341_YELLOW);
    for (uint8_t skill = 0; skill < SKILL_COUNT; ++skill) {
        snprintf(value, sizeof(value), game.skills[skill] == 0 ? "%d" : "%+d",
            static_cast<int>(game.skills[skill]));
        drawProfileLine(3 + skill, SKILL_NAMES[skill], value, ILI9341_WHITE);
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

void handleExploreTouch(int x, int y) {
    if (pointInButton(x, y, exploreButton())) {
        startEncounter();
    } else if (pointInButton(x, y, shopButton())) {
        showStoreTab(StoreTab::Items);
        game.screen = Screen::Store;
        drawCurrentScreen();
    } else if (pointInButton(x, y, profileButton())) {
        profilePage = 0;
        game.screen = Screen::Profile;
        drawCurrentScreen();
    }
}

void handleCombatTouch(int x, int y) {
    if (game.combatMessageActive) {
        dismissCombatMessage();
        return;
    }

    if (pointInButton(x, y, RUN_BUTTON)) {
        game.screen = Screen::Explore;
        drawCurrentScreen();
    } else if (pointInButton(x, y, ATTACK_BUTTON)) {
        performPlayerAttack();
    } else if (pointInButton(x, y, WEAPON_BUTTON)) {
        openPicker(StoreTab::Weapons);
    } else if (pointInButton(x, y, POTION_BUTTON)) {
        openPicker(StoreTab::Potions);
    } else if (pointInButton(x, y, ROB_BUTTON)) {
        performTheft();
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
    game.combatMessageActive = false;
    game.counterattackPending = false;
    game.transitionPending = false;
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
        case Screen::CharacterSelection:
            handleCharacterSelectionTouch(x, y);
            break;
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
        case Screen::GameOver:
            handleGameOverTouch(x, y);
            break;
    }
}

void updateCombatMessage() {
    if (game.screen == Screen::Combat && game.combatMessageActive &&
        millis() - game.combatMessageStartedAt >=
            COMBAT_MESSAGE_DURATION_MS) {
        dismissCombatMessage();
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
    game.screen = Screen::CharacterSelection;
    game.playerIndex = NO_CHARACTER;
    game.monsterIndex = NO_CHARACTER;
    collectCharacterIndices();
    loadItems();
    loadSpells();
    loadMonsters();
    drawCurrentScreen();
}

void loop() {
    updateCombatMessage();
    handleTouch();
    delay(10);
}

