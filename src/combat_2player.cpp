// Two player tank combat. Each player has their own CYD with a joystick and
// buttons on an ADS1115. The two devices find each other over ESP-NOW, so no
// Wi-Fi network or password is needed.
//
// One device is the master: it runs the match and sends the result to the other
// one, which only sends its controls. The device with the lower MAC address is
// the master and has the left tank, so the two always agree about this.

#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "combat_tanks.h"

#include <Wire.h>
#include <Adafruit_ADS1X15.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/queue.h>

// CYD Application Package Information
#define CYD_APP_NAME       "Combat 2 Player"
#define CYD_APP_VERSION    "1.0.2"
#define CYD_APP_ICON       "art/combat.png"
#define CYD_APP_ID "combat_2player"

#define AUDIO_PIN 26

/* ===== ADS1115 CONTROLS ===== */
#define ADS1115_SDA_PIN 27
#define ADS1115_SCL_PIN 22
#define ADS1115_ADDRESS 0x48
#define ADS1115_CENTER 13200           // nominal centered reading (half of 3.3V)
#define ADS1115_CENTER_TOLERANCE 4000  // max offset accepted when calibrating center
#define ADS1115_DEADZONE 3000          // offset from center that counts as "centered"
#define ADS1115_FULL_OFFSET 11000      // offset from center that gives full speed
#define ADS1115_FIRE_THRESHOLD 20000   // A3 above this = fire button

// Screen direction of a higher voltage: 1 = right/down, -1 = left/up.
#define JOYSTICK_X_DIRECTION -1
#define JOYSTICK_Y_DIRECTION -1

/* ===== GAME TUNING ===== */
#define TICK_MS 20                // the match is calculated 50 times per second
#define MAX_TICKS_PER_LOOP 5
#define SECONDS(s) (int)((s) * 1000 / TICK_MS)

#define WIN_SCORE 5
#define TANK_SPEED 1.2f           // pixels per tick with the joystick fully pushed
#define TURN_TICKS 6              // ticks between two of the 16 directions
#define SHELL_SPEED 3             // pixels per tick
#define SHELL_LIFE SECONDS(4)     // a shell bounces around until then
#define HIT_SPIN SECONDS(1.5)     // a tank that was hit spins, and is safe meanwhile
#define PUSH_MIN 50               // pixels a tank is pushed when it is hit
#define PUSH_MAX 100
#define PUSH_ANGLE 45             // degrees to either side of the shell's direction
#define PUSH_TRIES 30
#define NO_FIRE_TIME SECONDS(1)   // at the start of a match
#define FINISHED_TIME SECONDS(2.5)

/* ===== PLAYFIELD ===== */
#define HUD_HEIGHT 20
#define TILE_SIZE 10
#define FIELD_COLUMNS (SCREEN_WIDTH / TILE_SIZE)
#define FIELD_ROWS ((SCREEN_HEIGHT - HUD_HEIGHT) / TILE_SIZE)
#define FIELD_WIDTH (FIELD_COLUMNS * TILE_SIZE)
#define FIELD_HEIGHT (FIELD_ROWS * TILE_SIZE)
#define SPRITE_SCALE 1
#define TANK_SIZE (TANK_SPRITE_SIZE * SPRITE_SCALE)
#define SHELL_RADIUS 2
#define TANK_START_X 24

/* ===== NETWORK ===== */
#define RADIO_CHANNEL 1
#define PACKET_MAGIC 0x4254       // ignores other ESP-NOW devices nearby
#define PROTOCOL_VERSION 1        // raise this when a packet changes
#define HELLO_INTERVAL_MS 400
#define PAIRING_TIMEOUT_MS 1000   // the other device has to answer within this
#define PARTNER_TIMEOUT_MS 3000
#define INPUT_TIMEOUT_MS 300      // then the other tank stops

/* ===== COLORS (RGB332) ===== */
const uint8_t COLOR_BLACK = 0x00;
const uint8_t COLOR_GREY = 0x92;
const uint8_t COLOR_WHITE = 0xFF;
const uint8_t COLOR_YELLOW = 0xFC;
const uint8_t COLOR_WALL = 0x6F;
const uint8_t PLAYER_COLORS[2] = {0x1C, 0xF0};  // green and orange
// Tracks, hull and turret of each tank, see combat_tanks.h
const uint8_t TANK_COLORS[2][3] = {{0x0C, 0x18, 0x7D}, {0x84, 0xEC, 0xFA}};
const char *const PLAYER_NAMES[2] = {"GREEN", "ORANGE"};

/* ===== DIRECTIONS ===== */
// 16 directions, clockwise: 0 = up, 4 = right, 8 = down, 12 = left
const float directionX[16] = {
  0.000f, 0.383f, 0.707f, 0.924f, 1.000f, 0.924f, 0.707f, 0.383f,
  0.000f, -0.383f, -0.707f, -0.924f, -1.000f, -0.924f, -0.707f, -0.383f
};
const float directionY[16] = {
  -1.000f, -0.924f, -0.707f, -0.383f, 0.000f, 0.383f, 0.707f, 0.924f,
  1.000f, 0.924f, 0.707f, 0.383f, 0.000f, -0.383f, -0.707f, -0.924f
};

/* ===== ARENAS ===== */
// The left half of each arena. The right half is its mirror image, so neither
// player has an advantage. Leave at least two tiles for a tank to get through,
// and keep the start position free (column 2 and 3, row 10 and 11).
const char *const arenas[][FIELD_ROWS] = {
  { // One wall in the middle, as in the first version of the game
    "################",
    "#...............",
    "#...............",
    "#...............",
    "#...............",
    "#...............",
    "#...............",
    "#..............#",
    "#..............#",
    "#..............#",
    "#..............#",
    "#..............#",
    "#..............#",
    "#..............#",
    "#..............#",
    "#...............",
    "#...............",
    "#...............",
    "#...............",
    "#...............",
    "#...............",
    "################"
  },
  { // Bunkers
    "################",
    "#..............#",
    "#..............#",
    "#..............#",
    "#...............",
    "#.....####......",
    "#........#......",
    "#........#......",
    "#...............",
    "#.....#.........",
    "#.....#......###",
    "#.....#......###",
    "#.....#.........",
    "#...............",
    "#........#......",
    "#........#......",
    "#.....####......",
    "#...............",
    "#..............#",
    "#..............#",
    "#..............#",
    "################"
  },
  { // Pillars
    "################",
    "#...............",
    "#...............",
    "#...............",
    "#....##.........",
    "#....##.....##..",
    "#...........##..",
    "#...............",
    "#...............",
    "#.......##......",
    "#.......##.....#",
    "#.......##.....#",
    "#.......##......",
    "#...............",
    "#...............",
    "#...........##..",
    "#....##.....##..",
    "#....##.........",
    "#...............",
    "#...............",
    "#...............",
    "################"
  }
};
const uint8_t ARENA_COUNT = sizeof(arenas) / sizeof(arenas[0]);

/* ===== PACKETS ===== */
enum PacketType : uint8_t { PACKET_HELLO, PACKET_INPUT, PACKET_STATE };

struct __attribute__((packed)) PacketHeader {
  uint16_t magic;
  uint8_t version;
  uint8_t type;
};

struct __attribute__((packed)) HelloPacket {
  PacketHeader header;
};

struct __attribute__((packed)) InputPacket {
  PacketHeader header;
  int8_t turn;       // -1 = left, 0 = none, 1 = right
  int8_t drive;      // -100 = full speed back, 100 = full speed forward
  uint8_t fire;
  uint8_t readyFor;  // number of the match this player is ready for
};

enum Phase : uint8_t {
  PHASE_READY,    // waiting until both players press fire
  PHASE_PLAYING,
  PHASE_FINISHED  // the last hit is shown for a moment
};

struct __attribute__((packed)) TankState {
  int16_t x;  // top left corner
  int16_t y;
  uint8_t direction;
  int16_t shellX;  // center, -1 if there is no shell
  int16_t shellY;
  uint8_t score;
  uint8_t ready;
};

struct __attribute__((packed)) StatePacket {
  PacketHeader header;
  uint8_t phase;
  uint8_t matchNumber;  // never 0
  uint8_t arena;
  uint8_t hasWinner;    // the scores are those of the match before
  uint8_t sound;
  uint8_t soundCount;   // goes up with every sound, so a lost packet is no problem
  TankState tanks[2];
};

/* ===== GAME STATE ===== */
struct Controls {
  int8_t turn;
  int8_t drive;
  bool fire;
};

// Only used by the master
struct Tank {
  float x;
  float y;
  uint8_t direction;
  int turnWait;
  int spinTicks;
  bool shellActive;
  float shellX;
  float shellY;
  uint8_t shellDirection;
  int shellTicks;
};

Tank tanks[2];
int phaseTicks = 0;
Controls remoteControls = {};
uint8_t remoteReadyFor = 0;

// What is shown on the screen. The master calculates it, the other receives it.
StatePacket state = {};

/* ===== LINK STATE ===== */
enum LinkState { LINK_SEARCHING, LINK_PAIRING, LINK_CONNECTED };

struct ReceivedPacket {
  uint8_t mac[6];
  uint8_t length;
  uint8_t data[sizeof(StatePacket)];
};

const uint8_t BROADCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
QueueHandle_t packetQueue = nullptr;
LinkState linkState = LINK_SEARCHING;
uint8_t ownMac[6];
uint8_t partnerMac[6];
bool isMaster = false;
bool stateReceived = false;
bool connectionLost = false;
unsigned long pairingStarted = 0;
unsigned long lastPartnerPacket = 0;
unsigned long lastHello = 0;
unsigned long helloDelay = 0;
unsigned long lastSend = 0;
unsigned long lastTick = 0;

/* ===== LOCAL CONTROLS ===== */
Adafruit_ADS1115 ads;
bool gameReady = false;
bool controlsInitialized = false;
int joystickCenterX = ADS1115_CENTER;
int joystickCenterY = ADS1115_CENTER;
Controls localControls = {};
bool fireTapped = false;
uint8_t localReadyFor = 0;

// 0 = left tank, 1 = right tank
int ownPlayer() {
  return isMaster ? 0 : 1;
}

/* ===================================================== */
/* ======================= SOUND ======================= */
/* ===================================================== */

struct Note {
  uint16_t frequency;  // 0 = silence
  uint16_t duration;   // 0 = end of the sound
};

enum SoundId : uint8_t {
  SOUND_NONE,
  SOUND_FIRE,
  SOUND_BOUNCE,
  SOUND_HIT,
  SOUND_LEFT_WINS,   // each side plays its own win or lose melody
  SOUND_RIGHT_WINS
};

const Note fireNotes[] = {{2200, 40}, {0, 0}};
const Note bounceNotes[] = {{1200, 25}, {0, 0}};
const Note hitNotes[] = {
  {60, 40}, {200, 40}, {60, 40}, {200, 40}, {60, 40}, {200, 40},
  {60, 40}, {200, 40}, {60, 60}, {0, 0}
};
const Note winNotes[] = {
  {523, 80}, {0, 20}, {659, 80}, {0, 20}, {784, 80}, {0, 20}, {1047, 80},
  {0, 20}, {784, 400}, {0, 0}
};
const Note loseNotes[] = {
  {392, 300}, {0, 100}, {392, 300}, {0, 100}, {392, 300}, {0, 100},
  {311, 900}, {0, 0}
};

const Note *currentNote = nullptr;
unsigned long noteEnd = 0;

void playNote(const Note *note) {
  if (note->duration == 0) {
    noTone(AUDIO_PIN);
    currentNote = nullptr;
    return;
  }
  currentNote = note;
  noteEnd = millis() + note->duration;
  if (note->frequency > 0) {
    tone(AUDIO_PIN, note->frequency);
  } else {
    noTone(AUDIO_PIN);
  }
}

void updateSound() {
  if (currentNote != nullptr && (long)(millis() - noteEnd) >= 0) {
    playNote(currentNote + 1);
  }
}

void playSound(uint8_t sound) {
  switch (sound) {
    case SOUND_FIRE:
      playNote(fireNotes);
      break;
    case SOUND_BOUNCE:
      playNote(bounceNotes);
      break;
    case SOUND_HIT:
      playNote(hitNotes);
      break;
    case SOUND_LEFT_WINS:
    case SOUND_RIGHT_WINS:
      playNote((sound == SOUND_LEFT_WINS) == (ownPlayer() == 0)
          ? winNotes : loseNotes);
      break;
  }
}

// Plays a sound on both devices. Only the master calls this.
void triggerSound(uint8_t sound) {
  state.sound = sound;
  state.soundCount++;
  playSound(sound);
}

/* ===================================================== */
/* ================== MATCH (MASTER) =================== */
/* ===================================================== */

// Coordinates are inside the playfield, everything outside is a wall.
bool isWall(int x, int y) {
  if (x < 0 || y < 0 || x >= FIELD_WIDTH || y >= FIELD_HEIGHT) return true;
  int column = x / TILE_SIZE;
  if (column >= FIELD_COLUMNS / 2) column = FIELD_COLUMNS - 1 - column;
  return arenas[state.arena][y / TILE_SIZE][column] == '#';
}

// Works for areas up to the size of a tile plus the corners in between.
bool areaHitsWall(int x, int y, int size) {
  for (int offsetY = 0;; offsetY = min(offsetY + TILE_SIZE, size - 1)) {
    for (int offsetX = 0;; offsetX = min(offsetX + TILE_SIZE, size - 1)) {
      if (isWall(x + offsetX, y + offsetY)) return true;
      if (offsetX == size - 1) break;
    }
    if (offsetY == size - 1) break;
  }
  return false;
}

bool tankFits(int player, float x, float y) {
  const Tank &other = tanks[1 - player];
  return !areaHitsWall((int)floorf(x), (int)floorf(y), TANK_SIZE) &&
      (fabsf(x - other.x) >= TANK_SIZE || fabsf(y - other.y) >= TANK_SIZE);
}

// Copies what both players have to see.
void updateState() {
  for (int player = 0; player < 2; player++) {
    const Tank &tank = tanks[player];
    TankState &shown = state.tanks[player];
    shown.x = (int)floorf(tank.x);
    shown.y = (int)floorf(tank.y);
    shown.direction = tank.direction;
    shown.shellX = tank.shellActive ? (int)floorf(tank.shellX) : -1;
    shown.shellY = tank.shellActive ? (int)floorf(tank.shellY) : -1;
  }
}

void placeTanks() {
  for (int player = 0; player < 2; player++) {
    tanks[player] = {};
    tanks[player].x = player == 0
        ? TANK_START_X : FIELD_WIDTH - TANK_START_X - TANK_SIZE;
    tanks[player].y = (FIELD_HEIGHT - TANK_SIZE) / 2;
    tanks[player].direction = player == 0 ? 4 : 12;
  }
}

// Waits for both players. The scores of the last match stay on the screen.
void startReadyPhase() {
  state.phase = PHASE_READY;
  state.matchNumber = state.matchNumber % 255 + 1;
  state.tanks[0].ready = state.tanks[1].ready = 0;
  phaseTicks = 0;
}

void startMatch() {
  state.phase = PHASE_PLAYING;
  state.arena = (state.arena + 1) % ARENA_COUNT;
  state.hasWinner = 0;
  state.tanks[0].score = state.tanks[1].score = 0;
  phaseTicks = 0;
  placeTanks();
}

void moveTank(int player, const Controls &controls) {
  Tank &tank = tanks[player];
  if (tank.spinTicks > 0) {
    tank.spinTicks--;
    if (tank.spinTicks % 2 == 0) tank.direction = (tank.direction + 1) % 16;
    return;
  }

  if (tank.turnWait > 0) tank.turnWait--;
  if (controls.turn == 0) {
    tank.turnWait = 0;  // a tap always turns at once
  } else if (tank.turnWait == 0) {
    tank.direction = (tank.direction + (controls.turn > 0 ? 1 : 15)) % 16;
    tank.turnWait = TURN_TICKS;
  }

  // Each axis on its own, so a tank slides along a wall
  float speed = constrain(controls.drive, -100, 100) * TANK_SPEED / 100.0f;
  float x = tank.x + directionX[tank.direction] * speed;
  float y = tank.y + directionY[tank.direction] * speed;
  if (tankFits(player, x, tank.y)) tank.x = x;
  if (tankFits(player, tank.x, y)) tank.y = y;
}

void fireShell(int player) {
  Tank &tank = tanks[player];
  tank.shellActive = true;
  tank.shellX = tank.x + TANK_SIZE / 2;
  tank.shellY = tank.y + TANK_SIZE / 2;
  tank.shellDirection = tank.direction;
  tank.shellTicks = 0;
  triggerSound(SOUND_FIRE);
}

bool shellHitsWall(float x, float y) {
  return areaHitsWall((int)floorf(x) - SHELL_RADIUS,
      (int)floorf(y) - SHELL_RADIUS, SHELL_RADIUS * 2 + 1);
}

// True if a wall is between the centers of the two positions.
bool wallBetween(float x1, float y1, float x2, float y2) {
  int steps = (int)max(fabsf(x2 - x1), fabsf(y2 - y1)) + 1;
  for (int step = 0; step <= steps; step++) {
    float part = (float)step / steps;
    if (isWall((int)(x1 + (x2 - x1) * part) + TANK_SIZE / 2,
               (int)(y1 + (y2 - y1) * part) + TANK_SIZE / 2)) {
      return true;
    }
  }
  return false;
}

// Pushes a tank that was hit roughly the way the shell was going. Out of some
// random places it takes one that the shooter cannot see, or else the one that
// is farthest from the shooter's line of fire. If there is only wall that way,
// it looks in all directions.
void pushTank(int player, uint8_t shellDirection) {
  Tank &tank = tanks[player];
  const Tank &shooter = tanks[1 - player];
  float bestX = tank.x;
  float bestY = tank.y;
  float bestDistance = -1.0f;

  for (int round = 0; round < 2 && bestDistance < 0; round++) {
    int maxAngle = round == 0 ? PUSH_ANGLE : 180;
    for (int attempt = 0; attempt < PUSH_TRIES; attempt++) {
      float angle = (shellDirection * 22.5f + random(-maxAngle, maxAngle + 1)) *
          DEG_TO_RAD;
      float distance = random(PUSH_MIN, PUSH_MAX + 1);
      float x = floorf(tank.x + sinf(angle) * distance);
      float y = floorf(tank.y - cosf(angle) * distance);
      if (!tankFits(player, x, y)) continue;

      if (wallBetween(shooter.x, shooter.y, x, y)) {
        tank.x = x;
        tank.y = y;
        return;
      }
      float offLine = fabsf(
          (x - shooter.x) * directionY[shooter.direction] -
          (y - shooter.y) * directionX[shooter.direction]);
      if (offLine > bestDistance) {
        bestDistance = offLine;
        bestX = x;
        bestY = y;
      }
    }
  }
  tank.x = bestX;
  tank.y = bestY;
}

void hitTank(int player) {
  int shooter = 1 - player;
  pushTank(player, tanks[shooter].shellDirection);
  tanks[shooter].shellActive = false;
  tanks[player].spinTicks = HIT_SPIN;
  state.tanks[shooter].score++;
  Serial.printf("Hit: %u - %u\n", state.tanks[0].score, state.tanks[1].score);

  if (state.tanks[shooter].score < WIN_SCORE) {
    triggerSound(SOUND_HIT);
    return;
  }
  tanks[player].shellActive = false;
  state.phase = PHASE_FINISHED;
  state.hasWinner = 1;
  phaseTicks = 0;
  triggerSound(shooter == 0 ? SOUND_LEFT_WINS : SOUND_RIGHT_WINS);
}

// Moves one pixel at a time, so a shell never jumps over a corner.
void moveShell(int player) {
  Tank &tank = tanks[player];
  const Tank &target = tanks[1 - player];
  bool bounced = false;

  for (int step = 0; step < SHELL_SPEED && tank.shellActive; step++) {
    float x = tank.shellX + directionX[tank.shellDirection];
    if (shellHitsWall(x, tank.shellY)) {
      tank.shellDirection = (16 - tank.shellDirection) % 16;
      bounced = true;
    } else {
      tank.shellX = x;
    }
    float y = tank.shellY + directionY[tank.shellDirection];
    if (shellHitsWall(tank.shellX, y)) {
      tank.shellDirection = (24 - tank.shellDirection) % 16;
      bounced = true;
    } else {
      tank.shellY = y;
    }

    if (target.spinTicks == 0 &&
        tank.shellX >= target.x && tank.shellX < target.x + TANK_SIZE &&
        tank.shellY >= target.y && tank.shellY < target.y + TANK_SIZE) {
      hitTank(1 - player);
      return;
    }
  }

  if (++tank.shellTicks >= SHELL_LIFE) {
    tank.shellActive = false;
  } else if (bounced) {
    triggerSound(SOUND_BOUNCE);
  }
}

void tickMatch(const Controls controls[2]) {
  phaseTicks++;
  switch (state.phase) {
    case PHASE_READY:
      if (state.tanks[0].ready && state.tanks[1].ready) startMatch();
      break;

    case PHASE_PLAYING:
      for (int player = 0; player < 2; player++) {
        moveTank(player, controls[player]);
        const Tank &tank = tanks[player];
        if (controls[player].fire && !tank.shellActive &&
            tank.spinTicks == 0 && phaseTicks > NO_FIRE_TIME) {
          fireShell(player);
        }
      }
      for (int player = 0; player < 2 && state.phase == PHASE_PLAYING; player++) {
        if (tanks[player].shellActive) moveShell(player);
      }
      break;

    case PHASE_FINISHED: {
      const Controls idle = {};
      moveTank(0, idle);
      moveTank(1, idle);
      if (phaseTicks >= FINISHED_TIME) startReadyPhase();
      break;
    }
  }
  updateState();
}

/* ===================================================== */
/* ====================== NETWORK ====================== */
/* ===================================================== */

PacketHeader makeHeader(PacketType type) {
  PacketHeader header = {PACKET_MAGIC, PROTOCOL_VERSION, type};
  return header;
}

// Runs in the Wi-Fi task, so the packet is only stored here for the game loop.
void onPacketReceived(const esp_now_recv_info_t *info, const uint8_t *data,
                      int length) {
  ReceivedPacket packet;
  if (length < (int)sizeof(PacketHeader) || length > (int)sizeof(packet.data)) {
    return;
  }
  memcpy(packet.mac, info->src_addr, sizeof(packet.mac));
  packet.length = length;
  memcpy(packet.data, data, length);
  xQueueSend(packetQueue, &packet, 0);
}

bool addPeer(const uint8_t *mac) {
  if (esp_now_is_peer_exist(mac)) return true;
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, mac, 6);
  peer.channel = RADIO_CHANNEL;
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  return esp_now_add_peer(&peer) == ESP_OK;
}

bool startRadio() {
  packetQueue = xQueueCreate(16, sizeof(ReceivedPacket));
  if (packetQueue == nullptr) return false;
  WiFi.persistent(false);  // do not change the saved Wi-Fi settings
  if (!WiFi.mode(WIFI_STA)) return false;
  WiFi.setSleep(false);    // sleeping delays packets
  return esp_wifi_set_channel(RADIO_CHANNEL, WIFI_SECOND_CHAN_NONE) == ESP_OK &&
      esp_wifi_get_mac(WIFI_IF_STA, ownMac) == ESP_OK &&
      esp_now_init() == ESP_OK &&
      esp_now_register_recv_cb(onPacketReceived) == ESP_OK &&
      addPeer(BROADCAST_MAC);
}

void leavePartner() {
  if (linkState != LINK_SEARCHING) esp_now_del_peer(partnerMac);
  connectionLost = linkState == LINK_CONNECTED;
  linkState = LINK_SEARCHING;
  stateReceived = false;
  lastHello = millis();
  helloDelay = random(50, HELLO_INTERVAL_MS);
}

// Starts talking to a device. It counts as connected once it answers.
void choosePartner(const uint8_t *mac) {
  if (linkState != LINK_SEARCHING) esp_now_del_peer(partnerMac);
  memcpy(partnerMac, mac, sizeof(partnerMac));
  if (!addPeer(partnerMac)) {
    linkState = LINK_SEARCHING;
    return;
  }
  linkState = LINK_PAIRING;
  pairingStarted = lastPartnerPacket = lastTick = millis();
  isMaster = memcmp(ownMac, partnerMac, sizeof(ownMac)) < 0;
  stateReceived = false;
  localReadyFor = remoteReadyFor = 0;
  remoteControls = {};

  if (isMaster) {
    state = {};
    state.header = makeHeader(PACKET_STATE);
    state.arena = random(ARENA_COUNT);
    placeTanks();
    startReadyPhase();
    updateState();
  }
  Serial.printf("Found a player, this device is the %s\n",
      isMaster ? "master" : "client");
}

void handlePacket(const ReceivedPacket &packet) {
  PacketHeader header;
  memcpy(&header, packet.data, sizeof(header));
  if (header.magic != PACKET_MAGIC || header.version != PROTOCOL_VERSION) return;
  bool fromPartner = linkState != LINK_SEARCHING &&
      memcmp(packet.mac, partnerMac, sizeof(partnerMac)) == 0;

  if (header.type == PACKET_HELLO) {
    // The partner only searches again if it restarted or lost the connection
    if (linkState == LINK_SEARCHING ||
        (fromPartner && linkState == LINK_CONNECTED)) {
      choosePartner(packet.mac);
    }
    return;
  }

  // The other packets are only sent to a chosen partner. While searching, accept
  // whoever chose this device. A choice is not changed before it times out, or
  // three devices could keep taking each other's partner away.
  if (!fromPartner) {
    if (linkState != LINK_SEARCHING) return;
    choosePartner(packet.mac);
    if (linkState != LINK_PAIRING) return;
  }

  if (header.type == PACKET_INPUT && isMaster &&
      packet.length == sizeof(InputPacket)) {
    InputPacket input;
    memcpy(&input, packet.data, sizeof(input));
    remoteControls.turn = input.turn;
    remoteControls.drive = input.drive;
    remoteControls.fire = input.fire != 0;
    remoteReadyFor = input.readyFor;
  } else if (header.type == PACKET_STATE && !isMaster &&
      packet.length == sizeof(StatePacket)) {
    uint8_t lastSoundCount = state.soundCount;
    memcpy(&state, packet.data, sizeof(state));
    state.arena %= ARENA_COUNT;
    state.tanks[0].direction %= 16;
    state.tanks[1].direction %= 16;
    if (stateReceived && state.soundCount != lastSoundCount) {
      playSound(state.sound);
    }
    stateReceived = true;
  } else {
    return;
  }

  lastPartnerPacket = millis();
  if (linkState == LINK_PAIRING) {
    linkState = LINK_CONNECTED;
    connectionLost = false;
    Serial.println("Connected");
  }
}

void sendHello() {
  HelloPacket hello = {makeHeader(PACKET_HELLO)};
  esp_now_send(BROADCAST_MAC, (const uint8_t *)&hello, sizeof(hello));
}

void sendToPartner() {
  if (isMaster) {
    esp_now_send(partnerMac, (const uint8_t *)&state, sizeof(state));
    return;
  }
  InputPacket input = {};
  input.header = makeHeader(PACKET_INPUT);
  input.turn = localControls.turn;
  input.drive = localControls.drive;
  input.fire = localControls.fire;
  input.readyFor = localReadyFor;
  esp_now_send(partnerMac, (const uint8_t *)&input, sizeof(input));
}

void updateLink() {
  ReceivedPacket packet;
  while (xQueueReceive(packetQueue, &packet, 0) == pdTRUE) {
    handlePacket(packet);
  }

  unsigned long now = millis();
  if (linkState == LINK_PAIRING && now - pairingStarted > PAIRING_TIMEOUT_MS) {
    leavePartner();
  } else if (linkState == LINK_CONNECTED &&
      now - lastPartnerPacket > PARTNER_TIMEOUT_MS) {
    Serial.println("Connection lost");
    leavePartner();
  }

  if (linkState == LINK_SEARCHING) {
    if (now - lastHello >= helloDelay) {
      sendHello();
      lastHello = now;
      // Not always the same time, or two devices could keep missing each other
      helloDelay = HELLO_INTERVAL_MS + random(100);
    }
  }
}

/* ===================================================== */
/* ====================== CONTROLS ===================== */
/* ===================================================== */

// Use the resting position as center, unless the stick is being held.
int calibrateCenter(int reading) {
  return abs(reading - ADS1115_CENTER) <= ADS1115_CENTER_TOLERANCE
      ? reading : ADS1115_CENTER;
}

// Returns -100 to 100: how far the joystick is pushed along one axis.
int joystickAmount(int reading, int center) {
  int offset = reading - center;
  int distance = abs(offset) - ADS1115_DEADZONE;
  if (distance <= 0) return 0;
  int amount = min(100, 10 + distance * 90 /
      (ADS1115_FULL_OFFSET - ADS1115_DEADZONE));
  return offset > 0 ? amount : -amount;
}

void updateControls() {
  int xReading = ads.readADC_SingleEnded(0);
  int yReading = ads.readADC_SingleEnded(1);
  bool firePressed = ads.readADC_SingleEnded(3) > ADS1115_FIRE_THRESHOLD;

  if (!controlsInitialized) {
    joystickCenterX = calibrateCenter(xReading);
    joystickCenterY = calibrateCenter(yReading);
    localControls.fire = firePressed;
    controlsInitialized = true;
  }
  int right = joystickAmount(xReading, joystickCenterX) * JOYSTICK_X_DIRECTION;
  int down = joystickAmount(yReading, joystickCenterY) * JOYSTICK_Y_DIRECTION;
  localControls.turn = right > 0 ? 1 : right < 0 ? -1 : 0;
  localControls.drive = -down;
  fireTapped = firePressed && !localControls.fire;
  localControls.fire = firePressed;
}

/* ===================================================== */
/* ======================= DRAWING ===================== */
/* ===================================================== */

static uint16_t frameRow[SCREEN_WIDTH];

class CombatCanvas : public GFXcanvas8 {
public:
  CombatCanvas() : GFXcanvas8(SCREEN_WIDTH, SCREEN_HEIGHT, false) {}

  // Together with the Wi-Fi code this does not fit in the fixed memory, so it
  // is reserved here. Call this before Wi-Fi starts, it needs one large block.
  bool allocate() {
    buffer = static_cast<uint8_t *>(malloc(SCREEN_WIDTH * SCREEN_HEIGHT));
    return buffer != nullptr;
  }
};

CombatCanvas frame;

struct Area {
  int x;
  int y;
  int width;
  int height;
};

// Two tanks and two shells, where they are on the screen now
Area shownAreas[4] = {};
uint32_t shownScreen = 0;  // see screenId()

uint16_t rgb332To565(uint8_t color) {
  uint16_t red = (color >> 5) & 0x07;
  uint16_t green = (color >> 2) & 0x07;
  uint16_t blue = color & 0x03;

  red = (red << 2) | (red >> 1);
  green = (green << 3) | green;
  blue = (blue << 3) | (blue << 1) | (blue >> 1);

  return (red << 11) | (green << 5) | blue;
}

void presentArea(const Area &area) {
  int left = max(area.x, 0);
  int top = max(area.y, 0);
  int right = min(area.x + area.width, SCREEN_WIDTH);
  int bottom = min(area.y + area.height, SCREEN_HEIGHT);
  if (left >= right || top >= bottom) return;

  const uint8_t *pixels = frame.getBuffer();
  tft.startWrite();
  tft.setAddrWindow(left, top, right - left, bottom - top);
  for (int y = top; y < bottom; y++) {
    for (int x = left; x < right; x++) {
      frameRow[x - left] = rgb332To565(pixels[y * SCREEN_WIDTH + x]);
    }
    tft.writePixels(frameRow, right - left);
  }
  tft.endWrite();
}

void drawText(const char *text, int x, int y, int size, uint8_t color) {
  frame.setTextSize(size);
  frame.setTextColor(color);
  frame.setCursor(x, y);
  frame.print(text);
}

void drawCenteredText(const char *text, int y, int size, uint8_t color) {
  drawText(text, (SCREEN_WIDTH - (int)strlen(text) * 6 * size) / 2, y, size,
      color);
}

void drawTank(int player) {
  const TankState &tank = state.tanks[player];
  for (int row = 0; row < TANK_SPRITE_SIZE; row++) {
    const char *pixels = tankSprites[tank.direction][row];
    for (int column = 0; column < TANK_SPRITE_SIZE; column++) {
      char pixel = pixels[column];
      if (pixel == '.') continue;
      int shade = pixel == '#' ? 0 : pixel == 'o' ? 1 : 2;
      frame.fillRect(tank.x + column * SPRITE_SCALE,
          HUD_HEIGHT + tank.y + row * SPRITE_SCALE,
          SPRITE_SCALE, SPRITE_SCALE, TANK_COLORS[player][shade]);
    }
  }
}

void drawArena() {
  for (int row = 0; row < FIELD_ROWS; row++) {
    for (int column = 0; column < FIELD_COLUMNS; column++) {
      if (isWall(column * TILE_SIZE, row * TILE_SIZE)) {
        frame.fillRect(column * TILE_SIZE, HUD_HEIGHT + row * TILE_SIZE,
            TILE_SIZE, TILE_SIZE, COLOR_WALL);
      }
    }
  }
}

void drawHud() {
  char score[4];
  snprintf(score, sizeof(score), "%u", state.tanks[0].score);
  drawText(score, 6, 3, 2, PLAYER_COLORS[0]);
  snprintf(score, sizeof(score), "%u", state.tanks[1].score);
  drawText(score, SCREEN_WIDTH - 6 - (int)strlen(score) * 12, 3, 2,
      PLAYER_COLORS[1]);
  if (ownPlayer() == 0) {
    drawText("YOU", 34, 7, 1, COLOR_WHITE);
  } else {
    drawText("YOU", SCREEN_WIDTH - 34 - 18, 7, 1, COLOR_WHITE);
  }
  char goal[24];
  snprintf(goal, sizeof(goal), "First to %d", WIN_SCORE);
  drawCenteredText(goal, 7, 1, COLOR_GREY);
}

void drawSearchingScreen(int dots) {
  drawCenteredText("COMBAT", 40, 5, COLOR_YELLOW);
  if (connectionLost) {
    drawCenteredText("Connection lost", 105, 2, 0xE0);
  }
  char text[] = "Looking for player 2...";
  text[strlen(text) - 3 + dots] = '\0';
  drawText(text, 22, 140, 2, COLOR_WHITE);
  drawCenteredText("Start this game on the other device too", 185, 1, COLOR_GREY);
}

void drawReadyBox() {
  const int own = ownPlayer();
  frame.fillRect(50, 62, 220, 136, COLOR_BLACK);
  frame.drawRect(50, 62, 220, 136, COLOR_WHITE);

  char text[40];
  if (state.hasWinner) {
    int winner = state.tanks[0].score > state.tanks[1].score ? 0 : 1;
    drawCenteredText(winner == own ? "YOU WIN!" : "YOU LOSE", 74, 3,
        PLAYER_COLORS[own]);
  } else {
    drawCenteredText("READY?", 74, 3, COLOR_YELLOW);
  }
  snprintf(text, sizeof(text), "You are the %s tank", PLAYER_NAMES[own]);
  drawCenteredText(text, 108, 1, PLAYER_COLORS[own]);

  bool ownReady = state.tanks[own].ready || localReadyFor == state.matchNumber;
  drawText("You:", 82, 128, 2, COLOR_WHITE);
  drawText(ownReady ? "ready" : "-", 166, 128, 2, COLOR_WHITE);
  drawText("Other:", 82, 150, 2, COLOR_WHITE);
  drawText(state.tanks[1 - own].ready ? "ready" : "-", 166, 150, 2, COLOR_WHITE);
  drawCenteredText(ownReady ? "Waiting for the other player"
      : state.hasWinner ? "Press fire to play again" : "Press fire when ready",
      180, 1, COLOR_GREY);
}

// Anything on the screen besides the tanks and shells. While this stays the
// same, only the areas around those have to be sent to the display.
uint32_t screenId(int dots) {
  if (linkState != LINK_CONNECTED) {
    return 0x80000000u | (connectionLost ? 0x100 : 0) | dots;
  }
  return 0x40000000u | (uint32_t)isMaster << 24 | (uint32_t)state.arena << 20 |
      (uint32_t)state.phase << 16 | (uint32_t)state.hasWinner << 15 |
      (uint32_t)(localReadyFor == state.matchNumber) << 14 |
      (uint32_t)(state.tanks[0].ready != 0) << 13 |
      (uint32_t)(state.tanks[1].ready != 0) << 12 |
      (uint32_t)(state.tanks[0].score & 15) << 4 | (state.tanks[1].score & 15);
}

void drawFrame() {
  int dots = linkState == LINK_CONNECTED ? 0 : millis() / 500 % 4;
  frame.fillScreen(COLOR_BLACK);
  Area areas[4] = {};

  if (linkState != LINK_CONNECTED) {
    drawSearchingScreen(dots);
  } else {
    drawArena();
    drawHud();
    for (int player = 0; player < 2; player++) {
      const TankState &tank = state.tanks[player];
      drawTank(player);
      areas[player] = {tank.x, HUD_HEIGHT + tank.y, TANK_SIZE, TANK_SIZE};
    }
    for (int player = 0; player < 2; player++) {
      const TankState &tank = state.tanks[player];
      if (tank.shellX < 0) continue;
      const int size = SHELL_RADIUS * 2 + 1;
      frame.fillCircle(tank.shellX, HUD_HEIGHT + tank.shellY, SHELL_RADIUS,
          COLOR_WHITE);
      areas[2 + player] = {tank.shellX - SHELL_RADIUS,
          HUD_HEIGHT + tank.shellY - SHELL_RADIUS, size, size};
    }
    if (state.phase == PHASE_READY) drawReadyBox();
  }

  uint32_t screen = screenId(dots);
  if (screen != shownScreen) {
    presentArea({0, 0, SCREEN_WIDTH, SCREEN_HEIGHT});
    shownScreen = screen;
  } else {
    for (int i = 0; i < 4; i++) {
      // One area for the old and the new position, unless they are far apart
      const Area &old = shownAreas[i];
      const Area &now = areas[i];
      if (old.width > 0 && now.width > 0 && abs(old.x - now.x) <= now.width &&
          abs(old.y - now.y) <= now.height) {
        int left = min(old.x, now.x);
        int top = min(old.y, now.y);
        presentArea({left, top, abs(old.x - now.x) + now.width,
            abs(old.y - now.y) + now.height});
      } else {
        presentArea(old);
        presentArea(now);
      }
    }
  }
  memcpy(shownAreas, areas, sizeof(shownAreas));
}

/* ===================================================== */
/* =================== SETUP AND LOOP ================== */
/* ===================================================== */

void showError(const char *message) {
  tft.fillScreen(ILI9341_BLACK);
  tft.setTextColor(ILI9341_RED);
  tft.setTextSize(2);
  tft.setCursor(16, 96);
  tft.println(message);
  Serial.printf("ERROR: %s\n", message);
}

void setup() {
  bool frameAllocated = frame.allocate();
  setup_display();
  setup_touch();
  if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
    cydReturnToMenu();
    return;
  }
  if (!frameAllocated) {
    showError("Not enough memory");
    return;
  }
  randomSeed(esp_random());
  pinMode(AUDIO_PIN, OUTPUT);
  frame.setTextWrap(false);

  Wire.begin(ADS1115_SDA_PIN, ADS1115_SCL_PIN);
  if (!ads.begin(ADS1115_ADDRESS, &Wire)) {
    showError("ADS1115 not found");
    return;
  }
  ads.setGain(GAIN_ONE);
  ads.setDataRate(RATE_ADS1115_860SPS);

  if (!startRadio()) {
    showError("Could not start Wi-Fi");
    return;
  }
  Serial.printf("Ready, %lu bytes of memory left\n",
      static_cast<unsigned long>(ESP.getFreeHeap()));
  gameReady = true;
}

void loop() {
  if (!gameReady) {
    delay(100);
    return;
  }
  unsigned long loopStart = millis();
  updateControls();
  updateLink();

  if (linkState == LINK_CONNECTED && fireTapped && state.phase == PHASE_READY &&
      (isMaster || stateReceived)) {
    localReadyFor = state.matchNumber;
  }

  if (linkState != LINK_SEARCHING) {
    if (isMaster && linkState == LINK_CONNECTED) {
      if (millis() - lastPartnerPacket > INPUT_TIMEOUT_MS) remoteControls = {};
      if (state.phase == PHASE_READY) {
        state.tanks[0].ready = localReadyFor == state.matchNumber;
        state.tanks[1].ready = remoteReadyFor == state.matchNumber;
      }
      const Controls controls[2] = {localControls, remoteControls};
      int ticks = 0;
      while (millis() - lastTick >= TICK_MS) {
        lastTick += TICK_MS;
        if (++ticks > MAX_TICKS_PER_LOOP) {
          lastTick = millis();  // too far behind, do not try to catch up
          break;
        }
        tickMatch(controls);
      }
    }
    if (millis() - lastSend >= TICK_MS - 2) {
      sendToPartner();
      lastSend = millis();
    }
  }

  drawFrame();
  updateSound();
  while (millis() - loopStart < TICK_MS) {
    delay(1);
    updateSound();
  }
}
