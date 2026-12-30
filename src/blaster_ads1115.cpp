#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_keyboard.h"

#include <Wire.h>
#include <Adafruit_ADS1X15.h>
#include <Preferences.h>

// CYD Application Package Information
#define CYD_APP_NAME       "blaster"
#define CYD_APP_VERSION    "1.0.6"
#define CYD_APP_ICON       "art/blaster.png"
#define CYD_APP_ID "blaster_ads1115"


#define AUDIO_PIN 26
#define MINY 28
#define SHIPSIZE 10
#define TARGETSIZE 16
#define SPRITE_SCALE 2

#define LARGE_TARGETSIZE (TARGETSIZE * 2)
#define LARGE_TARGET_PERCENT 25

#define MAX_TARGETS 5
#define MAX_EXPLOSIONS 20
#define MIN_BULLETS 3
#define MAX_BULLETS 10
#define BULLET_SPEED 4
#define EXPLOSIONSPEED 4
// A target that was shot is level 1, one destroyed by its debris is level 2 and
// so on. At this level no new targets appear until all explosions are over.
#define CHAIN_LIMIT 5

// High scores, kept in non-volatile storage
#define HIGH_SCORE_COUNT 10
#define MAX_NAME_LENGTH 12
#define HIGH_SCORE_NAMESPACE "blaster"
#define HIGH_SCORE_KEY "scores"
#define KEY_RELEASE_MS 60           // shorter gaps are the same key press
#define PLAY_AGAIN_DELAY_MS 1000    // so shooting does not skip the score list

// Targets that shoot back
#define MAX_ENEMY_BULLETS 20
#define ENEMY_BULLET_SIZE 8
#define BULLET_HIT_RANGE 6          // vertical distance at which two bullets collide
#define SHOOTER_START_PERCENT 10    // share of targets that shoot when the game starts
#define SHOOTER_SECONDS_PER_PERCENT 3
#define SHOOTER_MAX_PERCENT 80
#define SHOOTER_MIN_DELAY_MS 1500   // time between shots of one target
#define SHOOTER_MAX_DELAY_MS 3500

// Keeps the ship clear of the right edge, where targets appear.
#define SHIP_MAX_X (SCREEN_WIDTH - LARGE_TARGETSIZE - SHIPSIZE * 3)
#define ADS1115_SDA_PIN 27
#define ADS1115_SCL_PIN 22
#define ADS1115_ADDRESS 0x48
#define ADS1115_CENTER 13200         // nominal centered reading (half of 3.3V)
#define ADS1115_CENTER_TOLERANCE 4000 // max offset accepted when calibrating center
#define ADS1115_DEADZONE 3000        // offset from center that counts as "centered"
// Screen direction of a higher voltage: 1 = right/down, -1 = left/up.
#define JOYSTICK_X_DIRECTION -1
#define JOYSTICK_Y_DIRECTION -1
#define SHIP_SPEED 6                 // pixels moved per frame while joystick is held
#define ADS1115_FIRE_THRESHOLD 4000
#define ADS1115_SHOCKWAVE_THRESHOLD 20000

static uint8_t gameFramePixels[SCREEN_WIDTH * SCREEN_HEIGHT];
static uint16_t gameFrameRow[SCREEN_WIDTH];

class BlasterCanvas : public GFXcanvas8 {
public:
  BlasterCanvas() : GFXcanvas8(SCREEN_WIDTH, SCREEN_HEIGHT, false) {
    buffer = gameFramePixels;
  }
};

BlasterCanvas gameFrame;

const uint8_t FRAME_BLACK = 0x00;
const uint8_t FRAME_DARKGREY = 0x49;
const uint8_t FRAME_WHITE = 0xFF;
const uint8_t FRAME_RED = 0xE0;
const uint8_t targetColors[] = {
  0xE0, // Red
  0x1C, // Green
  0x03, // Blue
  0xFC, // Yellow
  0x1F, // Cyan
  0xE3, // Magenta
  0xF0, // Orange
  0xFF  // White
};
const int TARGET_COLOR_COUNT = sizeof(targetColors) / sizeof(targetColors[0]);

/* ===== SOUND STATE ===== */
bool soundActive = false;
unsigned long soundEndTime = 0;
int currentSoundFreq = 0;

int shockwaveX =0 ;
int shockwavePoints=0; 
int shockwaveactive=0;
int shockwavesound=0;
#define POINTS_FOR_SHOCKWAVE 10
#define SHOCKWAVE_SPEED 18
#define SHOCKWAVE_SIZE 25

int looptimer =0;
#define MINLOOPTIME 40  // loop time should be at-least 40 milisecods. 

Adafruit_ADS1115 ads;
bool adsInitialized = false;



/* ===== SHIP BITMAP (5x5) ===== */
const uint8_t shipBitmap[] PROGMEM = {
  0b10000000,
  0b01100000,
  0b01111000,
  0b01100000,
  0b10000000
};


/* ===== Explosion bitmap (8x8 ===== */
const uint8_t EXPLODETOP[] PROGMEM = {
  0b00011000,
  0b00111100,
  0b01111110,
  0b01100110,
  0b11000111,
  0b11000101,
  0b10100000,
  0b10010000
};

const uint8_t EXPLODEBOT[] PROGMEM = {
  0b10010000,
  0b10100000,
  0b11000101,
  0b11000111,
  0b01100110,
  0b01111110,
  0b00111100,
  0b00011000
};




const uint8_t bulletFrames[][4] PROGMEM = {

  // Frame 0
  {
    0b00000000,  // 0000
    0b01100000,  // 0110
    0b01100000,  // 0110
    0b00000000   // 0000
  },

  // Frame 1
  {
    0b10000000,  // 1000
    0b01100000,  // 0110
    0b01100000,  // 0110
    0b01110000   // 0111
  },

  // Frame 2
  {
    0b01100000,  // 0110
    0b01100000,  // 0110
    0b01100000,  // 0110
    0b01100000   // 0110
  },

  // Frame 3
  {
    0b00010000,  // 0001
    0b01100000,  // 0110
    0b01100000,  // 0110
    0b10000000   // 1000
  }
};

#define BULLET_FRAME_COUNT 4

// 8x8 rotating ring animation (vertical axis)
// Each frame is 8 rows (top to bottom)
const uint8_t ringFrames[][8] PROGMEM = {

  // Frame 0: full ring
  {
    0b00111100,
    0b01000010,
    0b10000001,
    0b10000001,
    0b10000001,
    0b10000001,
    0b01000010,
    0b00111100
  },

  // Frame 1: slightly turned
  {
    0b00011100,
    0b00100010,
    0b01000001,
    0b01000001,
    0b01000001,
    0b01000001,
    0b00100010,
    0b00011100
  },

  // Frame 2: more edge-on
  {
    0b00001100,
    0b00010010,
    0b00100001,
    0b00100001,
    0b00100001,
    0b00100001,
    0b00010010,
    0b00001100
  },

  // Frame 3: edge-on (vertical line)
  {
    0b00000100,
    0b00000100,
    0b00000100,
    0b00000100,
    0b00000100,
    0b00000100,
    0b00000100,
    0b00000100
  },

  // Frame 4: mirror of frame 2
  {
    0b00001100,
    0b01001000,
    0b10000100,
    0b10000100,
    0b10000100,
    0b10000100,
    0b01001000,
    0b00001100
  },

  // Frame 5: mirror of frame 1
  {
    0b00011100,
    0b01000100,
    0b10000010,
    0b10000010,
    0b10000010,
    0b10000010,
    0b01000100,
    0b00011100
  }
};

const uint8_t RING_FRAME_COUNT = sizeof(ringFrames) / 8;



/* ===== GAME STATE ===== */
bool gameOver = false;
int score = 0;
unsigned long gameStartTime = 0;
unsigned long gameEndSec = 0;

/* ===== BULLET ===== */
bool bulletActive = false;
int bulletX, bulletY;
uint8_t bulletFrame = 0;


/* ===== TARGET STRUCT ===== */
struct Target {
  bool active;
  int x;
  int y;
  int frame; // current frame in the animation
  uint8_t color;
  int size;  // TARGETSIZE or LARGE_TARGETSIZE
  bool shooter;
  unsigned long nextShot; // when a shooter fires next
};

Target targets[MAX_TARGETS];
int current_max_bullets=MIN_BULLETS;
int current_min_bullets=MIN_BULLETS;

/* ===== bullet STRUCT ===== */
struct bullet_struct {
  bool active;
  int x;
  int y;
  int frame; // current frame in the animation
};

bullet_struct bullets[MAX_BULLETS];
bullet_struct enemyBullets[MAX_ENEMY_BULLETS]; // x, y is the center

/* ===== Explosions STRUCT ===== */
struct Explosion {
  bool active;
  int x;
  int y;
  int lowery;
  uint8_t color;
  int size; // of each piece of debris, same as the target
  int level; // in the chain reaction, 1 = the target was shot
};

Explosion explosions[MAX_EXPLOSIONS];
bool spawningPaused = false; // after a long chain reaction, see CHAIN_LIMIT

/* ===== TIMING ===== */
unsigned long lastSpawn = 0;

/* ===== ROWS ===== */
int rows[] = {32, 62, 92, 122, 152, 182, 212};
const int ROWCOUNT = sizeof(rows) / sizeof(rows[0]);

bool controlsInitialized = false;
bool fireDown = false;
bool fireTapped = false;
bool shockwaveDown = false;
bool shockwaveTapped = false;
int joystickCenterX = ADS1115_CENTER;
int joystickCenterY = ADS1115_CENTER;
int shipDirectionX = 0; // -1 = left, 0 = stopped, 1 = right
int shipDirectionY = 0; // -1 = up, 0 = stopped, 1 = down
int shipX = 0;
int shipY = SCREEN_HEIGHT / 2;

/* ===== HIGH SCORES ===== */
struct HighScore {
  char name[MAX_NAME_LENGTH + 1];
  uint32_t score;  // 0 = empty place
  uint32_t seconds;
};

enum EndScreen {
  END_NOT_SHOWN,
  END_ENTER_NAME,
  END_SCORE_LIST
};

HighScore highScores[HIGH_SCORE_COUNT];
EndScreen endScreen = END_NOT_SHOWN;
int newScorePlace = -1; // place of the last game in the list, -1 = not in it
bool scoresSaved = true;
char playerName[MAX_NAME_LENGTH + 1] = ""; // offered again for the next score
CydKbState keyboard;
unsigned long lastKeyTouch = 0;
unsigned long scoreListShownAt = 0;

/*needed to compute diffaculy*/
unsigned long elapsedSeconds() {
  return (millis() - gameStartTime) / 1000;
}

void startSound(int freq, unsigned long durationMs) {
  if (soundActive) return;   // don't interrupt existing sound

  currentSoundFreq = freq;
  soundEndTime = millis() + durationMs;
  soundActive = true;

  tone(AUDIO_PIN, freq);
}

void fireSound() {
  startSound(2200, 40);   // short, sharp laser
}

void hitSound() {
  startSound(900, 90);    // slightly longer impact
}

void bulletHitSound() {
  if (shockwavesound == 0) soundActive = false; // replace the laser or hit sound
  startSound(1500, 60);   // beep
}

void shockwaveSound(){
    startSound(600,300);
    shockwavesound=1;
}

void updateSound() {
  if (shockwavesound>0) {
    // Static / buzz effect
    int jitter = random(-100, 300);
    tone(AUDIO_PIN, 600 + jitter);
  };


  if (soundActive && millis() >= soundEndTime) {
    noTone(AUDIO_PIN);
    soundActive = false;
    shockwavesound=0;
  }
}




void soundCrash() {
  for (int f = 800; f > 200; f -= 20) {
    tone(AUDIO_PIN, f);
    delay(10);
  }
  noTone(AUDIO_PIN);
}


/* ===== HELPERS ===== */
int targetSpeed() {
  int t = elapsedSeconds();
  int speed = 1 + (t / 20);   // +1 speed every 20 seconds
  if (speed > 5) speed = 5;  // cap
  return speed;
}

unsigned long spawnDelay() {
  unsigned long t = elapsedSeconds();
  long d = 1400 - (t * 15);   // very slow reduction
  if (d < 350) d = 350;       // cap
  return d;
}


// Chance that a new target shoots back, growing as the game goes on.
int shooterPercent() {
  unsigned long percent =
      SHOOTER_START_PERCENT + elapsedSeconds() / SHOOTER_SECONDS_PER_PERCENT;
  return percent > SHOOTER_MAX_PERCENT ? SHOOTER_MAX_PERCENT : percent;
}

unsigned long nextShotTime() {
  return millis() + random(SHOOTER_MIN_DELAY_MS, SHOOTER_MAX_DELAY_MS);
}

bool rectsOverlap(int x1, int y1, int size1, int x2, int y2, int size2) {
  return x1 < x2 + size2 && x2 < x1 + size1 &&
         y1 < y2 + size2 && y2 < y1 + size1;
}

void spawnTarget() {
  for (int i = 0; i < MAX_TARGETS; i++) {
    if (!targets[i].active) {
      targets[i].active = true;
      targets[i].size = random(100) < LARGE_TARGET_PERCENT
          ? LARGE_TARGETSIZE : TARGETSIZE;
      targets[i].x = SCREEN_WIDTH - targets[i].size;
      targets[i].y = min(rows[random(ROWCOUNT)], SCREEN_HEIGHT - targets[i].size);
      targets[i].shooter = random(100) < shooterPercent();
      targets[i].nextShot = nextShotTime();
      targets[i].frame=0;
      targets[i].color = targetColors[random(TARGET_COLOR_COUNT)];
      return;
    }
  }
}

void spawnBullet(int x , int y) {
  for (int i = 0; i < current_max_bullets; i++) {
    if (!bullets[i].active) {
      bullets[i].active = true;
      bullets[i].x = x;
      bullets[i].y = y;
      bullets[i].frame=0;
      fireSound();
      return;
    }
  }
}



void spawnEnemyBullet(int x, int y) {
  for (int i = 0; i < MAX_ENEMY_BULLETS; i++) {
    if (!enemyBullets[i].active) {
      enemyBullets[i].active = true;
      enemyBullets[i].x = x;
      enemyBullets[i].y = y;
      enemyBullets[i].frame = 0;
      return;
    }
  }
}

void spawnExplosion(int startx, int starty, uint8_t color, int size, int level) {
  for (int i = 0; i < MAX_EXPLOSIONS; i++) {
    if (!explosions[i].active) {
      explosions[i].active = true;
      explosions[i].x = startx;
      explosions[i].y = starty;
      explosions[i].lowery = starty;
      explosions[i].color = color;
      explosions[i].size = size;
      explosions[i].level = level;
      return;
    }
  }
}

void explodeTarget(Target &target, int level = 1) {
  target.active = false;
  score++;
  spawnExplosion(target.x, target.y, target.color, target.size, level);
  if (level >= CHAIN_LIMIT) spawningPaused = true;
}

bool explosionsActive() {
  for (int i = 0; i < MAX_EXPLOSIONS; i++) {
    if (explosions[i].active) return true;
  }
  return false;
}

void resetGame() {
  score = 0;
  gameOver = false;
  endScreen = END_NOT_SHOWN;
  spawningPaused = false;
  shipX = 0;
  shipY = SCREEN_HEIGHT / 2;
  bulletActive = false;
  current_max_bullets=MIN_BULLETS;
  current_min_bullets=MIN_BULLETS;
  shockwaveX =0 ;
  shockwavePoints=0; 
  shockwaveactive=0;
  shockwavesound=0;

  for (int i = 0; i < MAX_TARGETS; i++) {
    targets[i].active = false;
  }
  for (int i = 0; i < MAX_EXPLOSIONS; i++) {
    explosions[i].active = false;
  }
  for (int i = 0; i < MAX_ENEMY_BULLETS; i++) {
    enemyBullets[i].active = false;
  }
  for (int i = 0; i < MAX_BULLETS; i++) {
    bullets[i].active = false;
  }
  

  gameStartTime = millis();
  lastSpawn = millis();
  gameEndSec=0;
}


/* ===== HIGH SCORES ===== */
void loadHighScores() {
  memset(highScores, 0, sizeof(highScores));
  Preferences preferences;
  if (!preferences.begin(HIGH_SCORE_NAMESPACE, true)) return; // none saved yet
  if (preferences.getBytesLength(HIGH_SCORE_KEY) == sizeof(highScores)) {
    preferences.getBytes(HIGH_SCORE_KEY, highScores, sizeof(highScores));
  }
  preferences.end();
  for (int i = 0; i < HIGH_SCORE_COUNT; i++) {
    highScores[i].name[MAX_NAME_LENGTH] = '\0';
  }
}

bool saveHighScores() {
  Preferences preferences;
  if (!preferences.begin(HIGH_SCORE_NAMESPACE, false)) return false;
  bool saved = preferences.putBytes(HIGH_SCORE_KEY, highScores,
      sizeof(highScores)) == sizeof(highScores);
  preferences.end();
  return saved;
}

// Returns the place a score gets in the list, or -1 if it is too low. With
// equal scores the older one stays ahead.
int highScorePlace(int newScore) {
  if (newScore <= 0) return -1;
  for (int i = 0; i < HIGH_SCORE_COUNT; i++) {
    if ((uint32_t)newScore > highScores[i].score) return i;
  }
  return -1;
}

void addHighScore(int place, const char *name, int newScore,
                  unsigned long seconds) {
  for (int i = HIGH_SCORE_COUNT - 1; i > place; i--) {
    highScores[i] = highScores[i - 1];
  }
  HighScore entry = {};
  strncpy(entry.name, name, MAX_NAME_LENGTH);
  entry.score = newScore;
  entry.seconds = seconds;
  highScores[place] = entry;
}

void drawText(const char *text, int x, int y, int size, uint16_t color) {
  tft.setTextSize(size);
  tft.setTextColor(color);
  tft.setCursor(x, y);
  tft.print(text);
}

void drawTextRight(const char *text, int right, int y, int size, uint16_t color) {
  drawText(text, right - (int)strlen(text) * 6 * size, y, size, color);
}

void drawTextCentered(const char *text, int y, int size, uint16_t color) {
  drawText(text, (SCREEN_WIDTH - (int)strlen(text) * 6 * size) / 2, y, size,
      color);
}

void showScoreList() {
  endScreen = END_SCORE_LIST;
  scoreListShownAt = millis();
  tft.fillScreen(ILI9341_BLACK);
  drawTextCentered("GAME OVER", 2, 2, ILI9341_RED);

  char text[48];
  snprintf(text, sizeof(text), "Your score: %d   Time: %lu seconds", score,
      gameEndSec);
  drawTextCentered(text, 22, 1, ILI9341_WHITE);
  drawText("TOP 10", 34, 38, 1, ILI9341_CYAN);
  drawTextRight("SCORE", 244, 38, 1, ILI9341_CYAN);
  drawTextRight("SECONDS", 316, 38, 1, ILI9341_CYAN);

  for (int i = 0; i < HIGH_SCORE_COUNT; i++) {
    const HighScore &entry = highScores[i];
    int y = 50 + i * 17;
    uint16_t color = i == newScorePlace ? ILI9341_YELLOW : ILI9341_WHITE;
    snprintf(text, sizeof(text), "%d", i + 1);
    drawTextRight(text, 26, y, 2, color);
    if (entry.score == 0) {
      drawText("-", 34, y, 2, ILI9341_DARKGREY);
      continue;
    }
    drawText(entry.name, 34, y, 2, color);
    snprintf(text, sizeof(text), "%lu", (unsigned long)entry.score);
    drawTextRight(text, 244, y, 2, color);
    snprintf(text, sizeof(text), "%lu", (unsigned long)entry.seconds);
    drawTextRight(text, 316, y, 2, color);
  }
  if (scoresSaved) {
    drawTextCentered("Press fire to play again", 227, 1, ILI9341_WHITE);
  } else {
    drawTextCentered("Score could not be saved. Press fire to play again",
        227, 1, ILI9341_RED);
  }
}

// Shows the message, if there is one, in place of the name.
void drawNameBox(const char *message) {
  tft.fillRect(8, 36, 304, 26, ILI9341_BLACK);
  tft.drawRect(8, 36, 304, 26, ILI9341_WHITE);
  drawText("Name:", 14, 45, 1, ILI9341_YELLOW);
  if (message != nullptr) {
    drawText(message, 54, 45, 1, ILI9341_RED);
  } else {
    drawText(cydKeyboardBuffer, 54, 41, 2, ILI9341_WHITE);
  }
}

void showNameEntry() {
  endScreen = END_ENTER_NAME;
  tft.fillScreen(ILI9341_BLACK);
  char text[48];
  snprintf(text, sizeof(text), "TOP 10! PLACE %d", newScorePlace + 1);
  drawTextCentered(text, 4, 2, ILI9341_YELLOW);
  snprintf(text, sizeof(text), "Score: %d   Time: %lu seconds", score,
      gameEndSec);
  drawTextCentered(text, 24, 1, ILI9341_WHITE);
  cydKeyboardBegin(tft, ts, keyboard, 0, 66, 320, 174);
  strcpy(cydKeyboardBuffer, playerName);
  drawNameBox(nullptr);
  // A finger that is on the screen already must not press a key
  keyboard.wasTouched = true;
  lastKeyTouch = millis();
}

void updateNameEntry() {
  if (ts.touched()) lastKeyTouch = millis();
  size_t oldLength = strlen(cydKeyboardBuffer);
  bool okPressed = cydKeyboardUpdate(tft, ts, keyboard) == 1;
  // Contact bounce: only a longer gap is a new key press
  if (!keyboard.wasTouched && millis() - lastKeyTouch < KEY_RELEASE_MS) {
    keyboard.wasTouched = true;
  }

  if (okPressed) {
    const char *name = cydKeyboardBuffer;
    while (*name == ' ') name++;
    if (*name == '\0') {
      cydKeyboardBuffer[0] = '\0';
      drawNameBox("Type your name first");
      return;
    }
    snprintf(playerName, sizeof(playerName), "%s", name);
    addHighScore(newScorePlace, playerName, score, gameEndSec);
    scoresSaved = saveHighScores();
    if (!scoresSaved) Serial.println("ERROR: high scores not saved");
    showScoreList();
    return;
  }
  if (strlen(cydKeyboardBuffer) != oldLength) {
    cydKeyboardBuffer[MAX_NAME_LENGTH] = '\0';
    drawNameBox(nullptr);
  }
}

// Shows the end of the game: first the name entry for a score in the top 10,
// then the list.
void updateGameOver() {
  if (endScreen == END_NOT_SHOWN) {
    gameEndSec = elapsedSeconds();
    soundCrash();
    scoresSaved = true;
    newScorePlace = highScorePlace(score);
    if (newScorePlace >= 0) {
      showNameEntry();
    } else {
      showScoreList();
    }
  } else if (endScreen == END_SCORE_LIST && fireTapped &&
      millis() - scoreListShownAt >= PLAY_AGAIN_DELAY_MS) {
    resetGame();
  }
}


/* ===== SETUP ===== */
void setup() {
  setup_display();
  setup_touch();
  if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
    cydReturnToMenu();
    return;
  }
  randomSeed(micros());
  pinMode(AUDIO_PIN, OUTPUT);

  Wire.begin(ADS1115_SDA_PIN, ADS1115_SCL_PIN);
  adsInitialized = ads.begin(ADS1115_ADDRESS, &Wire);
  if (!adsInitialized) {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(2);
    tft.setCursor(16, 96);
    tft.println("ADS1115 not found");
    Serial.println("ERROR: ADS1115 not found at I2C address 0x48");
    return;
  }
  ads.setGain(GAIN_ONE);
  // Three reads per frame at this rate take about as long as two at the default.
  ads.setDataRate(RATE_ADS1115_250SPS);
  Serial.println("ADS1115 controls initialized");

  loadHighScores();
  tft.fillScreen(ILI9341_BLACK);
  resetGame();
}

// Use the resting position as center, unless the stick is being held.
int calibrateCenter(int reading) {
  return abs(reading - ADS1115_CENTER) <= ADS1115_CENTER_TOLERANCE
      ? reading : ADS1115_CENTER;
}

// Returns -1, 0 or 1: which way the joystick is pushed along one axis.
int joystickDirection(int reading, int center) {
  int offset = reading - center;
  if (offset > ADS1115_DEADZONE) return 1;
  if (offset < -ADS1115_DEADZONE) return -1;
  return 0;
}

void updateControls() {
  if (!adsInitialized) {
    fireTapped = false;
    shockwaveTapped = false;
    return;
  }

  int xReading = ads.readADC_SingleEnded(0);
  int yReading = ads.readADC_SingleEnded(1);
  int buttonReading = ads.readADC_SingleEnded(3);

  if (!controlsInitialized) {
    joystickCenterX = calibrateCenter(xReading);
    joystickCenterY = calibrateCenter(yReading);
  }
  shipDirectionX = joystickDirection(xReading, joystickCenterX) * JOYSTICK_X_DIRECTION;
  shipDirectionY = joystickDirection(yReading, joystickCenterY) * JOYSTICK_Y_DIRECTION;

// swaped location of butotons. 
  bool shockwavePressed = buttonReading < ADS1115_FIRE_THRESHOLD;
  bool firePressed = buttonReading > ADS1115_SHOCKWAVE_THRESHOLD;
  if (!controlsInitialized) {
    fireDown = firePressed;
    shockwaveDown = shockwavePressed;
    controlsInitialized = true;
    fireTapped = false;
    shockwaveTapped = false;
    return;
  }

  fireTapped = firePressed && !fireDown;
  shockwaveTapped = shockwavePressed && !shockwaveDown;
  fireDown = firePressed;
  shockwaveDown = shockwavePressed;
}

void drawScaledBitmap(
  GFXcanvas8 &canvas,
  int x,
  int y,
  const uint8_t *bitmap,
  int width,
  int height,
  uint8_t color,
  int scale = SPRITE_SCALE
) {
  for (int row = 0; row < height; row++) {
    uint8_t rowBits = pgm_read_byte(bitmap + row);
    for (int column = 0; column < width; column++) {
      if (rowBits & (0x80 >> column)) {
        canvas.fillRect(
          x + column * scale,
          y + row * scale,
          scale,
          scale,
          color
        );
      }
    }
  }
}

uint16_t rgb332To565(uint8_t color) {
  uint16_t red = (color >> 5) & 0x07;
  uint16_t green = (color >> 2) & 0x07;
  uint16_t blue = color & 0x03;

  red = (red << 2) | (red >> 1);
  green = (green << 3) | green;
  blue = (blue << 3) | (blue << 1) | (blue >> 1);

  return (red << 11) | (green << 5) | blue;
}

void presentGameFrame() {
  uint8_t *pixels = gameFrame.getBuffer();
  tft.startWrite();
  tft.setAddrWindow(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);

  for (int y = 0; y < SCREEN_HEIGHT; y++) {
    int rowOffset = y * SCREEN_WIDTH;
    for (int x = 0; x < SCREEN_WIDTH; x++) {
      gameFrameRow[x] = rgb332To565(pixels[rowOffset + x]);
    }
    tft.writePixels(gameFrameRow, SCREEN_WIDTH);
  }

  tft.endWrite();
}

void blaster_game()
{
  if (gameOver) {
    updateGameOver();
    return;
  }

  shipX = constrain(shipX + shipDirectionX * SHIP_SPEED, 0, SHIP_MAX_X);
  shipY = constrain(shipY + shipDirectionY * SHIP_SPEED, MINY,
      SCREEN_HEIGHT - SHIPSIZE);

  if (shockwaveTapped) {
    if (shockwavePoints >= POINTS_FOR_SHOCKWAVE) {
      shockwaveX = -SHOCKWAVE_SIZE;
      shockwaveactive = 1;
      shockwavePoints = 0;
      shockwaveSound();
    }
  } else if (fireTapped) {
    spawnBullet(shipX + SHIPSIZE, shipY + SHIPSIZE / 2);
  }

  /* ===== MOVE BULLETS ===== */
 for (int i = 0; i < MAX_BULLETS; i++) {
    if (bullets[i].active) {
      bullets[i].x += BULLET_SPEED;
      bullets[i].frame++;
          if (bullets[i].frame>=BULLET_FRAME_COUNT){bullets[i].frame=0;};

      if (bullets[i].x > SCREEN_WIDTH) {
        bullets[i].active = false;
        if (current_min_bullets<current_max_bullets){current_max_bullets--;};
      }
    }
  }

// Move shockwave
 if (shockwaveactive>0){
   shockwaveX=shockwaveX+SHOCKWAVE_SPEED;
  for (int i = 0; i < MAX_TARGETS; i++) {
    if (!targets[i].active) continue;

    if ((targets[i].x >= shockwaveX) && (targets[i].x<=shockwaveX+SHOCKWAVE_SIZE))
        {
          explodeTarget(targets[i]);
        };
  };
   if (shockwaveX>SCREEN_WIDTH){
       shockwaveX=0;
       shockwaveactive=0;
       };
 }


  /* ===== MOVE ENEMY BULLETS ===== */
  const int enemyBulletSpeed = targetSpeed() * 2;
  for (int i = 0; i < MAX_ENEMY_BULLETS; i++) {
    if (enemyBullets[i].active) {
      enemyBullets[i].x -= enemyBulletSpeed;
      enemyBullets[i].frame = (enemyBullets[i].frame + 1) % BULLET_FRAME_COUNT;
      if (enemyBullets[i].x < -ENEMY_BULLET_SIZE) enemyBullets[i].active = false;
    }
  }

  /* ===== SPAWN TARGETS ===== */
  if (!spawningPaused && millis() - lastSpawn > spawnDelay()) {
    spawnTarget();
    lastSpawn = millis();
  }

  /* ===== MOVE TARGETS ===== */
  for (int i = 0; i < MAX_TARGETS; i++) {
    if (targets[i].active) {
      targets[i].x -= targetSpeed();
      targets[i].frame++;
          if (targets[i].frame>=RING_FRAME_COUNT){targets[i].frame=0;};

      if (targets[i].x < -targets[i].size) {
        targets[i].active = false;
        if (current_min_bullets<current_max_bullets){current_max_bullets--;};
      } else if (targets[i].shooter && targets[i].x > 0 &&
                 (long)(millis() - targets[i].nextShot) >= 0) {
        spawnEnemyBullet(targets[i].x, targets[i].y + targets[i].size / 2);
        targets[i].nextShot = nextShotTime();
      }
    }
  }


  /* ===== MOVE Explosions ===== */
  for (int i = 0; i < MAX_EXPLOSIONS; i++) {
    if (explosions[i].active) {
      explosions[i].y -= EXPLOSIONSPEED;
      explosions[i].lowery += EXPLOSIONSPEED;
      if (explosions[i].y < -explosions[i].size && explosions[i].lowery > SCREEN_HEIGHT) {
          explosions[i].active = false;
      }
    }
  }


  /* ===== COLLISIONS ===== */
  // Bullets against enemy bullets. They approach each other faster than their
  // own size, so also catch pairs that passed each other during this frame.
  for (int e = 0; e < MAX_ENEMY_BULLETS; e++) {
    for (int b = 0; b < MAX_BULLETS && enemyBullets[e].active; b++) {
      if (!bullets[b].active) continue;
      int gap = enemyBullets[e].x - bullets[b].x;
      int previousGap = gap + enemyBulletSpeed + BULLET_SPEED;
      if (gap <= ENEMY_BULLET_SIZE / 2 && previousGap >= -ENEMY_BULLET_SIZE / 2 &&
          abs(enemyBullets[e].y - bullets[b].y) <= BULLET_HIT_RANGE) {
        enemyBullets[e].active = false;
        bullets[b].active = false;
        bulletHitSound();
      }
    }

    if (enemyBullets[e].active &&
        rectsOverlap(shipX, shipY, SHIPSIZE,
                     enemyBullets[e].x - ENEMY_BULLET_SIZE / 2,
                     enemyBullets[e].y - ENEMY_BULLET_SIZE / 2, ENEMY_BULLET_SIZE)) {
      gameOver = true;
    }
  }

  // Chain reactions: debris sets off any other target it touches.
  for (int e = 0; e < MAX_EXPLOSIONS; e++) {
    for (int i = 0; i < MAX_TARGETS && explosions[e].active; i++) {
      if (!targets[i].active) continue;
      const Explosion &debris = explosions[e];
      if (rectsOverlap(debris.x, debris.y, debris.size,
                       targets[i].x, targets[i].y, targets[i].size) ||
          rectsOverlap(debris.x, debris.lowery, debris.size,
                       targets[i].x, targets[i].y, targets[i].size)) {
        explodeTarget(targets[i], debris.level + 1);
        hitSound();
      }
    }
  }
  if (spawningPaused && !explosionsActive()) {
    spawningPaused = false;
    lastSpawn = millis();
  }

  for (int i = 0; i < MAX_TARGETS; i++) {
    if (!targets[i].active) continue;

    for (int b=0;b<MAX_BULLETS && targets[i].active;b++){
    if (bullets[b].active &&
        bullets[b].x >= targets[i].x &&
        bullets[b].x <= targets[i].x + targets[i].size &&
        bullets[b].y >= targets[i].y &&
        bullets[b].y <= targets[i].y + targets[i].size) {

      bullets[b].active=false;
      explodeTarget(targets[i]);
      bulletActive = false;
      if (current_max_bullets<MAX_BULLETS){current_max_bullets++;};
      shockwavePoints++;
      hitSound();
        }
    }

    if (targets[i].active &&
        rectsOverlap(shipX, shipY, SHIPSIZE,
                     targets[i].x, targets[i].y, targets[i].size)) {

      gameOver = true;
    }
  }

  /* ===== DRAW ===== */
  gameFrame.fillScreen(FRAME_BLACK);
  gameFrame.setTextSize(2);
  gameFrame.setTextColor(FRAME_WHITE);

  gameFrame.setCursor(4, 4);
  gameFrame.print("Score:");
  gameFrame.print(score);
  gameFrame.print(" T:");
  gameFrame.print(elapsedSeconds());
  gameFrame.print(" B:");
  gameFrame.print(current_max_bullets);

  if (shockwavePoints >= POINTS_FOR_SHOCKWAVE) {
    gameFrame.fillRect(SCREEN_WIDTH - 40, 0, 40, 24, FRAME_DARKGREY);
    gameFrame.setCursor(SCREEN_WIDTH - 36, 4);
    gameFrame.print("SW");
  }

  if (shockwavePoints>0) {
    gameFrame.fillRect(max(SCREEN_WIDTH-POINTS_FOR_SHOCKWAVE,0), 26,
                       min(POINTS_FOR_SHOCKWAVE, shockwavePoints), 8, FRAME_WHITE);
  }

  if ((elapsedSeconds()/60)>current_min_bullets){current_min_bullets=min((int)(elapsedSeconds()/60),MAX_BULLETS);};

  drawScaledBitmap(gameFrame, shipX, shipY, shipBitmap, 5, 5, FRAME_WHITE);

  for (int i = 0; i < MAX_BULLETS; i++) {
    if (bullets[i].active) {
      gameFrame.drawBitmap(
        bullets[i].x - 1,
        bullets[i].y - 1,
        bulletFrames[bullets[i].frame],
        4,
        4,
        FRAME_WHITE
      );
    }
  }

  for (int i = 0; i < MAX_TARGETS; i++) {
    if (targets[i].active) {
      drawScaledBitmap(gameFrame, targets[i].x, targets[i].y,
                       ringFrames[targets[i].frame], 8, 8, targets[i].color,
                       targets[i].size / 8);
    }
  }

  for (int i = 0; i < MAX_ENEMY_BULLETS; i++) {
    if (enemyBullets[i].active) {
      drawScaledBitmap(gameFrame,
                       enemyBullets[i].x - ENEMY_BULLET_SIZE / 2,
                       enemyBullets[i].y - ENEMY_BULLET_SIZE / 2,
                       bulletFrames[enemyBullets[i].frame], 4, 4, FRAME_RED);
    }
  }

  for (int i = 0; i < MAX_EXPLOSIONS; i++) {
    if (explosions[i].active) {
      drawScaledBitmap(gameFrame, explosions[i].x, explosions[i].y,
                       EXPLODETOP, 8, 8, explosions[i].color,
                       explosions[i].size / 8);
      drawScaledBitmap(gameFrame, explosions[i].x, explosions[i].lowery,
                       EXPLODEBOT, 8, 8, explosions[i].color,
                       explosions[i].size / 8);
    }
  }

  if (shockwaveactive) {
    gameFrame.fillRect(max(shockwaveX, 0), 32, SHOCKWAVE_SIZE,
                       SCREEN_HEIGHT - 32, FRAME_WHITE);
  }

  presentGameFrame();
}
/* ===== LOOP ===== */
void loop() {
  looptimer=millis(); // record start of loop time
  if (!adsInitialized) {
    delay(100);
    return;
  }
  if (endScreen == END_ENTER_NAME) {
    updateNameEntry();
    delay(10);
    return;
  }
  updateControls();
  blaster_game();

  updateSound();

  while (millis()<looptimer+MINLOOPTIME)
    {
  delay(2);
  updateSound();
    };
}