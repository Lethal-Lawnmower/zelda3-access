// =============================================================================
//  Zelda 3: A Link to the Past — Blind Accessibility Module
//  Ported from Zelda: Link's Awakening DX HD AccessibilityManager.cs
//  Features: inventory narration, object scanning, navigation, screen
//  transition announcements, health/status, map/area names
//
//  ARCHITECTURE:
//  - TTS is provided by Tolk.dll (loaded dynamically in main.c), which talks
//    to NVDA, JAWS, or SAPI as a fallback. Accessibility_Speak() is the
//    single entry point for all speech output.
//  - Accessibility_Update() is called once per frame from main.c after
//    ZeldaRunFrame(). It polls game state variables to detect transitions
//    (screen changes, menu open/close, etc.) and announces them.
//  - Object scanning (F1/Shift+F1) iterates the 16-sprite array, filters by
//    category, sorts by distance, and lets the player cycle through results.
//  - Keybinds: F1=scan next/prev, F2=category next/prev, F3=speak target/nav,
//    F4=surroundings, M=map, P=pathfind, Y=coords, H=health.
//
//  KEY GAME VARIABLES (from variables.h):
//    main_module_index (0x10) — game state: 0=Intro, 1=FileSelect, 7=Dungeon,
//      9=Overworld, 14=Menus, 18=GameOver, 20=Attract/Prologue
//    player_is_indoors (0x1B) — 0=overworld, 1=inside
//    cur_palace_index_x2 (0x40C) — dungeon ID*2, or 0xFF for non-dungeon rooms
//    overworld_screen_index (0x8A) — which overworld screen (0-127)
//    dungeon_room_index (0xA0) — which room indoors
//    sprite_type[] (0xE20) — array of 16 sprite type IDs (0-242)
//    sprite_state[] (0xDD0) — array of 16 sprite states (0=inactive)
// =============================================================================

#include "accessibility.h"
#include "variables.h"
#include "zelda_rtl.h"
#include "hud.h"
#include "tile_detect.h"
#include "sprite.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

// ---------------------------------------------------------------------------
// Forward declarations for internal helpers
// ---------------------------------------------------------------------------
static void PollScreenTransition(void);
static void PollMenuState(void);
static void PollGameOverMenu(void);
static void PollSaveMenu(void);
static void PollAttractMode(void);
static void PollFluteMenu(void);
static int  GetSpriteWorldX(int k);
static int  GetSpriteWorldY(int k);
static bool IsSpriteActive(int k);
static int  DistanceToLink(int wx, int wy);
static const char *GetDirectionName(int dx, int dy);

// ---------------------------------------------------------------------------
// State tracking
// ---------------------------------------------------------------------------
static uint16 s_last_ow_screen = 0xFFFF;
static uint16 s_last_dungeon_room = 0xFFFF;
static uint8  s_last_main_module = 0xFF;
static bool   s_was_indoors = false;
static uint8  s_last_floor = 0xFF;

// Menu state tracking
static uint8  s_last_menu_state = 0;
static uint8  s_last_hud_item = 0xFF;
static uint8  s_last_bottle_index = 0xFF;
static bool   s_menu_was_open = false;

// Game Over menu tracking
static uint8  s_last_death_submodule = 0xFF;
static uint8  s_last_gameover_choice = 0xFF;
static bool   s_gameover_announced = false;

// Save menu tracking (in-game Select menu)
static uint8  s_last_save_choice = 0xFF;
static bool   s_save_menu_announced = false;

// Attract/Prologue tracking
static uint8  s_last_attract_state = 0xFF;
static uint8  s_last_attract_sequence = 0xFF;

// Flute menu tracking
static uint8  s_last_flute_selection = 0xFF;

// Object scanning state
typedef struct {
  int  sprite_index;    // -1 if invalid
  int  world_x, world_y;
  int  distance;
  uint8 type_id;
  const char *label;
} ScannedObject;

// Categories match Link's Awakening AccessibilityManager.NavCategory enum
enum {
  kCat_Entrances = 0,
  kCat_NPCs,
  kCat_Enemies,
  kCat_Chests,
  kCat_Items,
  kCat_All,       // ALttP bonus: show everything
  kCat_COUNT
};

static const char *kCategoryNames[kCat_COUNT] = {
  "Entrances", "NPCs", "Enemies", "Chests", "Items", "All"
};

#define MAX_SCANNED 32
static ScannedObject s_scan_list[MAX_SCANNED];
static int s_scan_count = 0;
static int s_scan_cursor = -1;
static int s_current_category = kCat_Entrances;

// Navigation lock
static int  s_nav_target_x = -1;
static int  s_nav_target_y = -1;
static const char *s_nav_target_label = NULL;

// ============================================================================
//  ITEM NAME TABLES
// ============================================================================

// HUD inventory item IDs 1-24 → friendly names
static const char *kInventoryItemNames[] = {
  "Nothing",           // 0
  "Bow",               // 1
  "Boomerang",         // 2
  "Hookshot",          // 3
  "Bombs",             // 4
  "Mushroom",          // 5
  "Fire Rod",          // 6
  "Ice Rod",           // 7
  "Bombos Medallion",  // 8
  "Ether Medallion",   // 9
  "Quake Medallion",   // 10
  "Lamp",              // 11
  "Hammer",            // 12
  "Flute",             // 13
  "Bug Net",           // 14
  "Book of Mudora",    // 15
  "Shovel",            // 16  (also BottleOld in old style)
  "Cane of Somaria",   // 17
  "Cane of Byrna",     // 18
  "Magic Cape",        // 19
  "Magic Mirror",      // 20
  "Bottle 1",          // 21
  "Bottle 2",          // 22
  "Bottle 3",          // 23
  "Bottle 4",          // 24
};

static const char *kBottleContentNames[] = {
  "Empty Bottle",     // 0 — no content (but have bottle)
  "Mushroom",         // 1
  "Red Potion",       // 2
  "Green Potion",     // 3
  "Blue Potion",      // 4
  "Fairy",            // 5
  "Bee",              // 6
  "Good Bee",         // 7
  "Magic Powder",     // 8 (varies by ROM, included for completeness)
};

static const char *kSwordNames[] = { "No Sword", "Fighter Sword", "Master Sword", "Tempered Sword", "Golden Sword" };
static const char *kShieldNames[] = { "No Shield", "Fighter Shield", "Red Shield", "Mirror Shield" };
static const char *kArmorNames[] = { "Green Mail", "Blue Mail", "Red Mail" };
static const char *kGlovesNames[] = { "No Gloves", "Power Glove", "Titan's Mitt" };

// ============================================================================
//  SPRITE TYPE NAME TABLE (243 entries from sprite_main.c)
// ============================================================================

// Category assignment matching LADX NavCategory:
//   kCat_Entrances=0  — doors, portals, warps, pipes
//   kCat_NPCs=1       — friendly characters, animals
//   kCat_Enemies=2    — hostile sprites, bosses
//   kCat_Chests=3     — treasure chests (most are tiles in ALttP, few are sprites)
//   kCat_Items=4      — pickups, drops, keys, hearts
//   -1                — skip (projectiles, effects, unused)
static const struct { const char *name; int category; } kSpriteInfo[] = {
  [0x00] = { "Raven", kCat_Enemies },
  [0x01] = { "Vulture", kCat_Enemies },
  [0x02] = { "Stalfos Head", kCat_Enemies },
  [0x03] = { NULL, -1 },
  [0x04] = { "Pull Switch", kCat_Entrances },
  [0x05] = { "Pull Switch", kCat_Entrances },
  [0x06] = { "Pull Switch", kCat_Entrances },
  [0x07] = { "Pull Switch", kCat_Entrances },
  [0x08] = { "Octorok", kCat_Enemies },
  [0x09] = { "Giant Moldorm", kCat_Enemies },
  [0x0A] = { "Octorok", kCat_Enemies },
  [0x0B] = { "Cucco", kCat_NPCs },
  [0x0C] = { "Octorok Stone", kCat_Enemies },
  [0x0D] = { "Buzzblob", kCat_Enemies },
  [0x0E] = { "Snapdragon", kCat_Enemies },
  [0x0F] = { "Octoballoon", kCat_Enemies },
  [0x10] = { "Octoballoon Baby", kCat_Enemies },
  [0x11] = { "Hinox", kCat_Enemies },
  [0x12] = { "Moblin", kCat_Enemies },
  [0x13] = { "Mini Helmasaur", kCat_Enemies },
  [0x14] = { "Thieves Town Grate", kCat_Entrances },
  [0x15] = { "Antifairy", kCat_Enemies },
  [0x16] = { "Elder", kCat_NPCs },
  [0x17] = { "Hoarder", kCat_Enemies },
  [0x18] = { "Mini Moldorm", kCat_Enemies },
  [0x19] = { "Poe", kCat_Enemies },
  [0x1A] = { "Smithy", kCat_NPCs },
  [0x1B] = { "Arrow", kCat_Items },
  [0x1C] = { "Statue", kCat_Entrances },
  [0x1D] = { "Flute Quest", kCat_NPCs },
  [0x1E] = { "Crystal Switch", kCat_Entrances },
  [0x1F] = { "Sick Kid", kCat_NPCs },
  [0x20] = { "Sluggula", kCat_Enemies },
  [0x21] = { "Water Switch", kCat_Entrances },
  [0x22] = { "Ropa", kCat_Enemies },
  [0x23] = { "Red Bari", kCat_Enemies },
  [0x24] = { "Blue Bari", kCat_Enemies },
  [0x25] = { "Talking Tree", kCat_NPCs },
  [0x26] = { "Hardhat Beetle", kCat_Enemies },
  [0x27] = { "Deadrock", kCat_Enemies },
  [0x28] = { "Dark World Hint NPC", kCat_NPCs },
  [0x29] = { "Villager", kCat_NPCs },
  [0x2A] = { "Sweeping Lady", kCat_NPCs },
  [0x2B] = { "Hobo", kCat_NPCs },
  [0x2C] = { "Lumberjacks", kCat_NPCs },
  [0x2D] = { "Telepathic Tile", kCat_Entrances },
  [0x2E] = { "Flute Kid", kCat_NPCs },
  [0x2F] = { "Maze Game Lady", kCat_NPCs },
  [0x30] = { "Maze Game Guy", kCat_NPCs },
  [0x31] = { "Fortune Teller", kCat_NPCs },
  [0x32] = { "Quarrel Brothers", kCat_NPCs },
  [0x33] = { "Rupee Pull", kCat_Entrances },
  [0x34] = { "Young Snitch Lady", kCat_NPCs },
  [0x35] = { "Innkeeper", kCat_NPCs },
  [0x36] = { "Witch", kCat_NPCs },
  [0x37] = { "Waterfall", kCat_Entrances },
  [0x38] = { "Eye Statue", kCat_Entrances },
  [0x39] = { "Locksmith", kCat_NPCs },
  [0x3A] = { "Magic Bat", kCat_NPCs },
  [0x3B] = { "Dash Item", kCat_Items },
  [0x3C] = { "Trough Boy", kCat_NPCs },
  [0x3D] = { "Old Snitch Lady", kCat_NPCs },
  [0x3E] = { "Hoarder", kCat_Enemies },
  [0x3F] = { "Guard", kCat_Enemies },
  [0x40] = { "Blue Guard", kCat_Enemies },
  [0x41] = { "Green Guard", kCat_Enemies },
  [0x42] = { "Red Guard", kCat_Enemies },
  [0x43] = { "Guard", kCat_Enemies },
  [0x44] = { "Blue Guard Bolt", kCat_Enemies },
  [0x45] = { "Spear Guard", kCat_Enemies },
  [0x46] = { "Blue Archer", kCat_Enemies },
  [0x47] = { "Green Bush Guard", kCat_Enemies },
  [0x48] = { "Red Javelin Guard", kCat_Enemies },
  [0x49] = { "Red Bush Guard", kCat_Enemies },
  [0x4A] = { "Bomb Guard", kCat_Enemies },
  [0x4B] = { "Green Knife Guard", kCat_Enemies },
  [0x4C] = { "Geldman", kCat_Enemies },
  [0x4D] = { "Toppo", kCat_Enemies },
  [0x4E] = { "Popo", kCat_Enemies },
  [0x4F] = { "Popo", kCat_Enemies },
  [0x50] = { "Cannonball", kCat_Enemies },
  [0x51] = { "Armos Statue", kCat_Enemies },
  [0x52] = { "King Zora", kCat_NPCs },
  [0x53] = { "Armos Knight", kCat_Enemies },
  [0x54] = { "Lanmolas", kCat_Enemies },
  [0x55] = { "Zora", kCat_Enemies },
  [0x56] = { "Walking Zora", kCat_Enemies },
  [0x57] = { "Desert Statue", kCat_Entrances },
  [0x58] = { "Crab", kCat_Enemies },
  [0x59] = { "Bird", kCat_NPCs },
  [0x5A] = { "Squirrel", kCat_NPCs },
  [0x5B] = { "Spark", kCat_Enemies },
  [0x5C] = { "Spark", kCat_Enemies },
  [0x5D] = { "Roller", kCat_Enemies },
  [0x5E] = { "Roller", kCat_Enemies },
  [0x5F] = { "Roller", kCat_Enemies },
  [0x60] = { "Roller", kCat_Enemies },
  [0x61] = { "Beamos", kCat_Enemies },
  [0x62] = { "Master Sword", kCat_Items },
  [0x63] = { "Debirando Pit", kCat_Enemies },
  [0x64] = { "Debirando", kCat_Enemies },
  [0x65] = { "Archery Game", kCat_NPCs },
  [0x66] = { "Wall Cannon", kCat_Enemies },
  [0x67] = { "Wall Cannon", kCat_Enemies },
  [0x68] = { "Wall Cannon", kCat_Enemies },
  [0x69] = { "Wall Cannon", kCat_Enemies },
  [0x6A] = { "Ball and Chain", kCat_Enemies },
  [0x6B] = { "Cannon Trooper", kCat_Enemies },
  [0x6C] = { "Mirror Portal", kCat_Entrances },
  [0x6D] = { "Rat", kCat_Enemies },
  [0x6E] = { "Rope", kCat_Enemies },
  [0x6F] = { "Keese", kCat_Enemies },
  [0x70] = { "Helmasaur Fireball", kCat_Enemies },
  [0x71] = { "Leever", kCat_Enemies },
  [0x72] = { "Fairy Pond", kCat_Entrances },
  [0x73] = { "Uncle", kCat_NPCs },
  [0x74] = { "Running Man", kCat_NPCs },
  [0x75] = { "Bottle Vendor", kCat_NPCs },
  [0x76] = { "Zelda", kCat_NPCs },
  [0x77] = { "Antifairy", kCat_Enemies },
  [0x78] = { "Mrs. Sahasrahla", kCat_NPCs },
  [0x79] = { "Bee", kCat_Enemies },
  [0x7A] = { "Agahnim", kCat_Enemies },
  [0x7B] = { "Agahnim Energy Ball", kCat_Enemies },
  [0x7C] = { "Green Stalfos", kCat_Enemies },
  [0x7D] = { "Big Spike", kCat_Enemies },
  [0x7E] = { "Firebar", kCat_Enemies },
  [0x7F] = { "Firebar", kCat_Enemies },
  [0x80] = { "Firesnake", kCat_Enemies },
  [0x81] = { "Hover", kCat_Enemies },
  [0x82] = { "Antifairy Circle", kCat_Enemies },
  [0x83] = { "Green Eyegore", kCat_Enemies },
  [0x84] = { "Red Eyegore", kCat_Enemies },
  [0x85] = { "Yellow Stalfos", kCat_Enemies },
  [0x86] = { "Kodongo", kCat_Enemies },
  [0x87] = { "Kodongo Fire", kCat_Enemies },
  [0x88] = { "Mothula", kCat_Enemies },
  [0x89] = { "Mothula Beam", kCat_Enemies },
  [0x8A] = { "Spike Block", kCat_Enemies },
  [0x8B] = { "Gibdo", kCat_Enemies },
  [0x8C] = { "Arrghus", kCat_Enemies },
  [0x8D] = { "Arrghi", kCat_Enemies },
  [0x8E] = { "Terrorpin", kCat_Enemies },
  [0x8F] = { "Blob", kCat_Enemies },
  [0x90] = { "Wallmaster", kCat_Enemies },
  [0x91] = { "Stalfos Knight", kCat_Enemies },
  [0x92] = { "Helmasaur King", kCat_Enemies },
  [0x93] = { "Bumper", kCat_Entrances },
  [0x94] = { "Pirogusu", kCat_Enemies },
  [0x95] = { "Laser Eye", kCat_Enemies },
  [0x96] = { "Laser Eye", kCat_Enemies },
  [0x97] = { "Laser Eye", kCat_Enemies },
  [0x98] = { "Laser Eye", kCat_Enemies },
  [0x99] = { "Pengator", kCat_Enemies },
  [0x9A] = { "Kyameron", kCat_Enemies },
  [0x9B] = { "Wizzrobe", kCat_Enemies },
  [0x9C] = { "Zoro", kCat_Enemies },
  [0x9D] = { "Zoro", kCat_Enemies },
  [0x9E] = { "Ostrich", kCat_NPCs },
  [0x9F] = { "Rabbit", kCat_NPCs },
  [0xA0] = { "Bird", kCat_NPCs },
  [0xA1] = { "Freezor", kCat_Enemies },
  [0xA2] = { "Kholdstare", kCat_Enemies },
  [0xA3] = { "Kholdstare Shell", kCat_Enemies },
  [0xA4] = { "Falling Ice", kCat_Enemies },
  [0xA5] = { "Red Zazak", kCat_Enemies },
  [0xA6] = { "Green Zazak", kCat_Enemies },
  [0xA7] = { "Stalfos", kCat_Enemies },
  [0xA8] = { "Green Zirro", kCat_Enemies },
  [0xA9] = { "Blue Zirro", kCat_Enemies },
  [0xAA] = { "Pikit", kCat_Enemies },
  [0xAB] = { "Crystal Maiden", kCat_NPCs },
  [0xAC] = { "Apple", kCat_Items },
  [0xAD] = { "Old Man", kCat_NPCs },
  [0xAE] = { "Pipe Down", kCat_Entrances },
  [0xAF] = { "Pipe Up", kCat_Entrances },
  [0xB0] = { "Pipe Right", kCat_Entrances },
  [0xB1] = { "Pipe Left", kCat_Entrances },
  [0xB2] = { "Bee", kCat_Items },
  [0xB3] = { "Pedestal Plaque", kCat_Entrances },
  [0xB4] = { "Purple Chest", kCat_Items },
  [0xB5] = { "Bomb Shop", kCat_NPCs },
  [0xB6] = { "Kiki", kCat_NPCs },
  [0xB7] = { "Blind Maiden", kCat_NPCs },
  [0xB8] = { "Dialogue Tester", kCat_NPCs },
  [0xB9] = { "Bully and Pink Ball", kCat_NPCs },
  [0xBA] = { "Whirlpool", kCat_Entrances },
  [0xBB] = { "Shopkeeper", kCat_NPCs },
  [0xBC] = { "Drunkard", kCat_NPCs },
  [0xBD] = { "Vitreous", kCat_Enemies },
  [0xBE] = { "Vitreous Eye", kCat_Enemies },
  [0xBF] = { "Lightning", kCat_Enemies },
  [0xC0] = { "Catfish", kCat_NPCs },
  [0xC1] = { "Agahnim", kCat_Enemies },
  [0xC2] = { "Boulder", kCat_Enemies },
  [0xC3] = { "Gibo", kCat_Enemies },
  [0xC4] = { "Thief", kCat_NPCs },
  [0xC5] = { "Medusa", kCat_Enemies },
  [0xC6] = { "4-Way Shooter", kCat_Enemies },
  [0xC7] = { "Pokey", kCat_Enemies },
  [0xC8] = { "Big Fairy", kCat_NPCs },
  [0xC9] = { "Tektite", kCat_Enemies },
  [0xCA] = { "Chain Chomp", kCat_Enemies },
  [0xCB] = { "Trinexx Rock Head", kCat_Enemies },
  [0xCC] = { "Trinexx Fire Head", kCat_Enemies },
  [0xCD] = { "Trinexx Ice Head", kCat_Enemies },
  [0xCE] = { "Blind", kCat_Enemies },
  [0xCF] = { "Swamola", kCat_Enemies },
  [0xD0] = { "Lynel", kCat_Enemies },
  [0xD1] = { "Bunny Beam", kCat_Enemies },
  [0xD2] = { "Flopping Fish", kCat_NPCs },
  [0xD3] = { "Stal", kCat_Enemies },
  [0xD4] = { "Landmine", kCat_Enemies },
  [0xD5] = { "Dig Game Guy", kCat_NPCs },
  [0xD6] = { "Ganon", kCat_Enemies },
  [0xD7] = { "Ganon", kCat_Enemies },
  [0xD8] = { "Heart", kCat_Items },
  [0xD9] = { "Green Rupee", kCat_Items },
  [0xDA] = { "Blue Rupee", kCat_Items },
  [0xDB] = { "Red Rupee", kCat_Items },
  [0xDC] = { "Bomb Drop", kCat_Items },
  [0xDD] = { "Arrow Drop", kCat_Items },
  [0xDE] = { "Heart Drop", kCat_Items },
  [0xDF] = { "Magic Drop Small", kCat_Items },
  [0xE0] = { "Magic Drop Large", kCat_Items },
  [0xE1] = { "5 Arrows", kCat_Items },
  [0xE2] = { "10 Arrows", kCat_Items },
  [0xE3] = { "Fairy", kCat_Items },
  [0xE4] = { "Small Key", kCat_Items },
  [0xE5] = { "Big Key", kCat_Items },
  [0xE6] = { "Shield", kCat_Items },
  [0xE7] = { "Mushroom", kCat_Items },
  [0xE8] = { "Fake Sword", kCat_Items },
  [0xE9] = { "Potion Shop", kCat_NPCs },
  [0xEA] = { "Heart Container", kCat_Items },
  [0xEB] = { "Heart Piece", kCat_Items },
  [0xEC] = { "Thrown Item", kCat_Items },
  [0xED] = { "Somaria Platform", kCat_Entrances },
  [0xEE] = { "Movable Mantle", kCat_Entrances },
  [0xEF] = { NULL, -1 },
  [0xF0] = { NULL, -1 },
  [0xF1] = { NULL, -1 },
  [0xF2] = { "Medallion Tablet", kCat_Entrances },
};

#define SPRITE_INFO_COUNT (sizeof(kSpriteInfo) / sizeof(kSpriteInfo[0]))

// ============================================================================
//  OVERWORLD AREA NAMES (64 light world + 64 dark world screens)
// ============================================================================

// Lookup by screen index (uint8 low byte). All 128 entries covered.
static const char *GetOverworldName(int idx) {
  idx &= 0xFF;  // use low byte
  switch (idx) {
  // ---- Light World (0x00 - 0x3F) ----
  case 0x00: return "Lost Woods";
  case 0x01: return "Lost Woods";  // big screen pair
  case 0x02: return "Lumberjack's Clearing";
  case 0x03: return "Death Mountain West";
  case 0x04: return "Death Mountain";  // big screen
  case 0x05: return "Death Mountain East";
  case 0x06: return "Turtle Rock Area";
  case 0x07: return "Death Mountain East Ledge";
  case 0x08: return "Lost Woods";
  case 0x09: return "Lost Woods";
  case 0x0A: return "Death Mountain West";
  case 0x0B: return "Zora's Domain";
  case 0x0C: return "Death Mountain";
  case 0x0D: return "Death Mountain";
  case 0x0E: return "Death Mountain East";
  case 0x0F: return "Death Mountain Fairy";
  case 0x10: return "Lost Woods South";
  case 0x11: return "Fortune Teller";
  case 0x12: return "Lumberjack House";
  case 0x13: return "Hyrule Castle Entrance";
  case 0x14: return "Sanctuary";
  case 0x15: return "Graveyard";
  case 0x16: return "Witch's Hut";
  case 0x17: return "Eastern Palace Entrance";
  case 0x18: return "Kakariko Village";
  case 0x19: return "Kakariko Village";
  case 0x1A: return "Hyrule Castle West";
  case 0x1B: return "Hyrule Castle";
  case 0x1C: return "Hyrule Castle East";
  case 0x1D: return "Hyrule Castle Moat";
  case 0x1E: return "Eastern Palace West";
  case 0x1F: return "Eastern Palace";
  case 0x20: return "Kakariko Village Southwest";
  case 0x21: return "Kakariko Village South";
  case 0x22: return "Kakariko Village Southeast";
  case 0x23: return "Central Hyrule North";
  case 0x24: return "North of Sanctuary";
  case 0x25: return "Central Hyrule";
  case 0x26: return "Sahasrahla's Area";
  case 0x27: return "East of Eastern Palace";
  case 0x28: return "Kakariko South";
  case 0x29: return "Library and Tavern";
  case 0x2A: return "Haunted Grove";
  case 0x2B: return "Link's House";
  case 0x2C: return "South of Eastern Palace";
  case 0x2D: return "Desert Northeast";
  case 0x2E: return "Race Track";
  case 0x2F: return "Desert North";
  case 0x30: return "Desert of Mystery";
  case 0x31: return "South Shore West";
  case 0x32: return "Haunted Grove South";
  case 0x33: return "South Shore";
  case 0x34: return "Lake Hylia Northwest";
  case 0x35: return "Lake Hylia";
  case 0x36: return "Lake Hylia East";
  case 0x37: return "Lake Hylia Southeast";
  case 0x38: return "Desert South";
  case 0x39: return "Great Swamp West";
  case 0x3A: return "Great Swamp";
  case 0x3B: return "Great Swamp East";
  case 0x3C: return "Lake Hylia South";
  case 0x3D: return "Lake Hylia Island";
  case 0x3E: return "South Shore Southeast";
  case 0x3F: return "South Hyrule";

  // ---- Dark World (0x40 - 0x7F) ----
  case 0x40: return "Skull Woods";
  case 0x41: return "Skull Woods";
  case 0x42: return "Skull Woods East";
  case 0x43: return "Dark Death Mountain West";
  case 0x44: return "Dark Death Mountain";
  case 0x45: return "Dark Death Mountain East";
  case 0x46: return "Turtle Rock";
  case 0x47: return "Dark Death Mountain Ledge";
  case 0x48: return "Skull Woods";
  case 0x49: return "Skull Woods";
  case 0x4A: return "Dark Death Mountain";
  case 0x4B: return "Catfish's Maw";
  case 0x4C: return "Dark Death Mountain";
  case 0x4D: return "Dark Death Mountain";
  case 0x4E: return "Dark Death Mountain East";
  case 0x4F: return "Dark Death Mountain";
  case 0x50: return "Skull Woods South";
  case 0x51: return "Skull Woods Clearing";
  case 0x52: return "Dark Lumberjack Area";
  case 0x53: return "Pyramid of Power";
  case 0x54: return "Dark Sanctuary";
  case 0x55: return "Dark Graveyard";
  case 0x56: return "Dark Witch Area";
  case 0x57: return "Palace of Darkness Entrance";
  case 0x58: return "Village of Outcasts";
  case 0x59: return "Village of Outcasts";
  case 0x5A: return "Pyramid West";
  case 0x5B: return "Pyramid of Power";
  case 0x5C: return "Pyramid East";
  case 0x5D: return "Dark Palace Area";
  case 0x5E: return "Palace of Darkness West";
  case 0x5F: return "Palace of Darkness";
  case 0x60: return "Village of Outcasts Southwest";
  case 0x61: return "Village of Outcasts South";
  case 0x62: return "Village of Outcasts Southeast";
  case 0x63: return "Dark Central Hyrule";
  case 0x64: return "Dark North Central";
  case 0x65: return "Dark Central";
  case 0x66: return "Dark Sahasrahla Area";
  case 0x67: return "Dark East";
  case 0x68: return "Digging Game";
  case 0x69: return "Dark Library Area";
  case 0x6A: return "Dark Haunted Grove";
  case 0x6B: return "Dark Link's House";
  case 0x6C: return "South of Dark Palace";
  case 0x6D: return "Dark Desert Northeast";
  case 0x6E: return "Dark Race Track";
  case 0x6F: return "Dark Desert North";
  case 0x70: return "Misery Mire";
  case 0x71: return "Dark South Shore West";
  case 0x72: return "Dark Haunted Grove South";
  case 0x73: return "Dark South Shore";
  case 0x74: return "Ice Lake Northwest";
  case 0x75: return "Ice Lake";
  case 0x76: return "Ice Lake East";
  case 0x77: return "Ice Lake Southeast";
  case 0x78: return "Misery Mire South";
  case 0x79: return "Dark Swamp West";
  case 0x7A: return "Dark Swamp";
  case 0x7B: return "Dark Swamp East";
  case 0x7C: return "Ice Lake South";
  case 0x7D: return "Ice Lake Island";
  case 0x7E: return "Dark South Shore Southeast";
  case 0x7F: return "Dark South Hyrule";

  // ---- Special areas (0x80+) ----
  case 0x80: return "Master Sword Clearing";
  case 0x81: return "Zora's Domain";

  default:
    if (idx >= 0x40 && idx < 0x80) return "Dark World";
    if (idx >= 0x80) return "Special Area";
    return "Light World";
  }
}

// ============================================================================
//  DUNGEON NAMES (by cur_palace_index_x2, which steps by 2)
// ============================================================================

// cur_palace_index_x2 / 2 gives the dungeon index:
//  0=Sewers/HC, 1=HC, 2=Eastern, 3=Desert, 4=Hera, 5=HC Tower,
//  6=PoD, 7=Swamp, 8=Skull, 9=Thieves, 10=Ice, 11=Misery, 12=Turtle, 13=GT
// 0xFF = not a dungeon (house, shop, cave, etc.)
static const char *kDungeonNames[] = {
  "Hyrule Castle Sewers", // 0
  "Hyrule Castle",        // 1
  "Eastern Palace",       // 2
  "Desert Palace",        // 3
  "Tower of Hera",        // 4
  "Hyrule Castle Tower",  // 5
  "Palace of Darkness",   // 6
  "Swamp Palace",         // 7
  "Skull Woods",          // 8
  "Thieves' Town",        // 9
  "Ice Palace",           // 10
  "Misery Mire",          // 11
  "Turtle Rock",          // 12
  "Ganon's Tower",        // 13
};

// ============================================================================
//  NON-DUNGEON INDOOR ROOM NAMES (houses, shops, caves)
//  Room IDs from the entrance data tables — these are the well-known ones.
// ============================================================================

typedef struct { uint16 room_id; const char *name; } RoomNameEntry;

static const RoomNameEntry kIndoorRoomNames[] = {
  // Houses
  { 0x0104, "Link's House" },
  { 0x00F4, "Sahasrahla's Hut" },
  { 0x00E4, "Blind's Hideout" },
  { 0x00E0, "Chicken House" },
  { 0x00E2, "Aginah's Cave" },
  { 0x00E8, "Sick Kid's House" },
  { 0x0100, "Tavern" },
  { 0x0112, "Library" },
  { 0x010E, "Kakariko Shop" },
  { 0x011E, "Dark World Shop" },
  { 0x00F0, "Lumberjack House" },
  { 0x00F6, "Fortune Teller Light" },
  { 0x0122, "Fortune Teller Dark" },
  { 0x010A, "Smithy" },
  { 0x0108, "Bomb Shop" },
  { 0x0116, "Lake Hylia Shop" },
  { 0x0118, "Potion Shop" },
  { 0x00FA, "Link's House" },  // alternate room ID
  // Sanctuary and church
  { 0x0012, "Sanctuary" },
  // Caves
  { 0x00E6, "Old Man Cave" },
  { 0x00EA, "Old Man's House" },
  { 0x00EC, "Death Mountain Cave" },
  { 0x00EE, "Spectacle Rock Cave" },
  { 0x00F2, "Paradox Cave" },
  { 0x00F8, "Fairy Fountain" },
  { 0x0114, "Waterfall of Wishing" },
  { 0x0120, "Pyramid Fairy" },
  { 0x00FC, "Dam" },
  { 0x00FE, "Mini Moldorm Cave" },
  { 0x0102, "Ice Rod Cave" },
  { 0x0106, "Cave 45" },
  { 0x0110, "Chest Game" },
  { 0x011A, "C-Shaped House" },
  { 0x011C, "Brewery" },
  { 0x010C, "Hype Cave" },
  { 0x0124, "Spike Cave" },
  { 0x0126, "Superbunny Cave" },
  { 0x0128, "Hookshot Cave" },
  { 0x012A, "Mimic Cave" },
  // Ganon / special
  { 0x0000, "Ganon's Room" },
  { 0, NULL }  // sentinel
};

static const char *GetIndoorRoomName(uint16 room_id) {
  for (int i = 0; kIndoorRoomNames[i].name != NULL; i++) {
    if (kIndoorRoomNames[i].room_id == room_id)
      return kIndoorRoomNames[i].name;
  }
  return NULL;
}

// ============================================================================
//  INITIALIZATION
// ============================================================================

void Accessibility_Init(void) {
  s_last_ow_screen = 0xFFFF;
  s_last_dungeon_room = 0xFFFF;
  s_last_main_module = 0xFF;
  s_was_indoors = false;
  s_last_floor = 0xFF;
  s_last_menu_state = 0;
  s_last_hud_item = 0xFF;
  s_last_bottle_index = 0xFF;
  s_menu_was_open = false;
  s_last_death_submodule = 0xFF;
  s_last_gameover_choice = 0xFF;
  s_gameover_announced = false;
  s_last_save_choice = 0xFF;
  s_save_menu_announced = false;
  s_last_attract_state = 0xFF;
  s_last_attract_sequence = 0xFF;
  s_last_flute_selection = 0xFF;
  s_scan_count = 0;
  s_scan_cursor = -1;
  s_current_category = kCat_Enemies;
  s_nav_target_x = -1;
  s_nav_target_y = -1;
  s_nav_target_label = NULL;
}

// ============================================================================
//  PER-FRAME UPDATE — call after ZeldaRunFrame()
// ============================================================================

void Accessibility_Update(void) {
  PollScreenTransition();
  PollMenuState();
  PollGameOverMenu();
  PollSaveMenu();
  PollAttractMode();
  PollFluteMenu();
}

// ============================================================================
//  SCREEN TRANSITION DETECTION
// ============================================================================

static void PollScreenTransition(void) {
  // Only check during active gameplay modules
  uint8 mod = main_module_index;
  bool indoors = player_is_indoors != 0;

  // Only track during gameplay modules (7=dungeon, 9=overworld, 11=special OW)
  if (mod != 7 && mod != 9 && mod != 11 && mod != 14)
    return;

  // Detect indoor/outdoor transition
  if (indoors != s_was_indoors) {
    s_was_indoors = indoors;
    if (indoors) {
      uint16 room = dungeon_room_index;
      const char *name = Accessibility_GetDungeonRoomName(room);
      char msg[128];
      snprintf(msg, sizeof(msg), "Entered %s", name);
      Accessibility_Speak(msg, true);
      s_last_dungeon_room = room;
      s_last_ow_screen = 0xFFFF;
    } else {
      // Just went outdoors — wait for screen index to stabilize
      // before announcing; just mark the transition
      s_last_ow_screen = 0xFFFF;
      s_last_dungeon_room = 0xFFFF;
    }
    // Clear scan list on transition
    s_scan_count = 0;
    s_scan_cursor = -1;
    return;
  }

  if (!indoors) {
    // Overworld screen change
    uint16 screen = overworld_screen_index;
    if (screen != s_last_ow_screen) {
      if (s_last_ow_screen != 0xFFFF) {
        const char *name = Accessibility_GetOverworldAreaName(screen);
        // Determine direction based on screen grid position
        int old_x = s_last_ow_screen & 0x07;
        int old_y = (s_last_ow_screen >> 3) & 0x07;
        int new_x = screen & 0x07;
        int new_y = (screen >> 3) & 0x07;
        const char *dir = "";
        if (new_y < old_y) dir = "north";
        else if (new_y > old_y) dir = "south";
        else if (new_x < old_x) dir = "west";
        else if (new_x > old_x) dir = "east";

        char msg[128];
        if (dir[0])
          snprintf(msg, sizeof(msg), "%s, %s", name, dir);
        else
          snprintf(msg, sizeof(msg), "%s", name);
        Accessibility_Speak(msg, false);
      } else {
        // First screen after transition — announce where we are
        const char *name = Accessibility_GetOverworldAreaName(screen);
        Accessibility_Speak(name, false);
      }
      s_scan_count = 0;
      s_scan_cursor = -1;
      s_last_ow_screen = screen;
    }
  } else {
    // Indoor room change (dungeon or otherwise)
    uint16 room = dungeon_room_index;
    if (room != s_last_dungeon_room && s_last_dungeon_room != 0xFFFF) {
      const char *name = Accessibility_GetDungeonRoomName(room);
      uint8 palace = BYTE(cur_palace_index_x2);
      char msg[128];
      if (palace != 0xFF) {
        // Actual dungeon — include floor
        uint8 floor = dung_cur_floor;
        if (floor != s_last_floor) {
          snprintf(msg, sizeof(msg), "%s, floor %d", name, floor);
          s_last_floor = floor;
        } else {
          snprintf(msg, sizeof(msg), "%s", name);
        }
      } else {
        snprintf(msg, sizeof(msg), "%s", name);
      }
      Accessibility_Speak(msg, false);
      s_scan_count = 0;
      s_scan_cursor = -1;
    }
    s_last_dungeon_room = room;
  }
}

// ============================================================================
//  MENU STATE POLLING — detects inventory open/close and cursor changes
// ============================================================================

static void PollMenuState(void) {
  // Menu is active when main_module_index == 14 (or saved) and submodule_index == 7
  // Actually the HUD runs via overworld_map_state when the menu module is active
  bool menu_open = (overworld_map_state >= 3 && overworld_map_state <= 12 &&
                    main_module_index == 14);

  if (menu_open && !s_menu_was_open) {
    Accessibility_OnMenuOpen();
    s_menu_was_open = true;
  } else if (!menu_open && s_menu_was_open) {
    Accessibility_OnMenuClose();
    s_menu_was_open = false;
    s_last_hud_item = 0xFF;
    s_last_bottle_index = 0xFF;
  }

  if (menu_open) {
    // Track cursor changes in normal menu
    if (overworld_map_state == 4) {
      uint8 item = hud_cur_item;
      if (item != s_last_hud_item) {
        Accessibility_OnMenuItemChanged(0, item);
        s_last_hud_item = item;
      }
    }
    // Track bottle menu changes
    if (overworld_map_state == 10) {
      uint8 bi = link_item_bottle_index;
      if (bi != s_last_bottle_index) {
        Accessibility_OnBottleMenuItemChanged(bi);
        s_last_bottle_index = bi;
      }
    }
  }
}

// ============================================================================
//  GAME OVER MENU — Continue / Save & Continue / Save & Quit
// ============================================================================

static const char *kGameOverChoices[3] = {
  "Continue",
  "Save and Continue",
  "Save and Quit",
};

static void PollGameOverMenu(void) {
  // Module 12 = Game Over, submodule 9 = SaveAndOrContinue choice screen
  if (main_module_index != 18) {  // kMainRouting[18] = Module12_GameOver
    // Not in game over
    if (s_gameover_announced) {
      s_gameover_announced = false;
      s_last_gameover_choice = 0xFF;
    }
    return;
  }

  uint8 sub = submodule_index;

  // Announce "Game Over" when the death sequence starts
  if (!s_gameover_announced && sub >= 7) {
    Accessibility_Speak("Game Over", true);
    s_gameover_announced = true;
  }

  // The choice screen is at submodule 9
  if (sub == 9) {
    uint8 choice = subsubmodule_index;
    if (choice != s_last_gameover_choice && choice < 3) {
      Accessibility_Speak(kGameOverChoices[choice], true);
      s_last_gameover_choice = choice;
    }
  }
}

// ============================================================================
//  SAVE MENU (in-game Select menu) — Save & Continue / Save & Quit
// ============================================================================

static const char *kSaveMenuChoices[2] = {
  "Save and Continue",
  "Save and Quit",
};

static void PollSaveMenu(void) {
  // Save menu is Module 14, submodule 11 (Module0E_0B_SaveMenu)
  // Uses choice_in_multiselect_box for the selection
  bool in_save_menu = (main_module_index == 14 && submodule_index == 11);

  if (in_save_menu) {
    if (!s_save_menu_announced) {
      Accessibility_Speak("Save Menu", true);
      s_save_menu_announced = true;
      s_last_save_choice = 0xFF;
    }
    uint8 choice = choice_in_multiselect_box;
    if (choice != s_last_save_choice && choice < 2) {
      Accessibility_Speak(kSaveMenuChoices[choice], true);
      s_last_save_choice = choice;
    }
  } else {
    if (s_save_menu_announced) {
      s_save_menu_announced = false;
      s_last_save_choice = 0xFF;
    }
  }
}

// ============================================================================
//  SPAWN SELECT MENU (after save & quit) — Sanctuary / Your House / Mountain
// ============================================================================

// Module 23 (0x17) = Module17_SaveAndQuit, then Module 27 (0x1B) = SpawnSelect
// choice_in_multiselect_box: 0 = first choice, 1 = second, 2 = third
// The options depend on game progress but are typically:
//  "Continue from Sanctuary", "Continue from Link's House", "Continue from Mountain"

// ============================================================================
//  ATTRACT MODE / PROLOGUE NARRATION
// ============================================================================

// The attract mode (Module 14 in kMainRouting, attract_state variable)
// tells the backstory. We narrate each scene transition.
static const char *kAttractSceneNames[] = {
  "The Prologue",                              // attract_sequence 0: PolkaDots with text
  "The land of Hyrule",                        // attract_sequence 1: World map
  "The king and the Wise Men seal Ganon",       // attract_sequence 2: Throne room
  "Princess Zelda is imprisoned",               // attract_sequence 3: Prison
  "Agahnim at the altar",                       // attract_sequence 4: Agahnim's altar
};

static void PollAttractMode(void) {
  // Module14_Attract is kMainRouting[20] (index 20 in the table)
  // But the attract_state and attract_sequence are at ram+0x22 and ram+0x23
  // The attract module is main_module_index == 20 (0x14)
  if (main_module_index != 20) {
    s_last_attract_state = 0xFF;
    s_last_attract_sequence = 0xFF;
    return;
  }

  uint8 state = attract_state;
  uint8 seq = attract_sequence;

  // Announce scene changes during the story sequences (states 5 and 8)
  if ((state == 5 || state == 8) && seq != s_last_attract_sequence) {
    if (seq < 5) {
      Accessibility_Speak(kAttractSceneNames[seq], false);
    }
    s_last_attract_sequence = seq;
  }

  // The actual story TEXT is handled by the existing dialogue accessibility
  // system in messaging.c (dialogue_message_index 0x112+). That system
  // already calls Accessibility_Speak for rendered text. We just provide
  // context for which scene we're in.

  s_last_attract_state = state;
}

// ============================================================================
//  FLUTE MENU (bird travel destinations)
// ============================================================================

static const char *kFluteDestinations[8] = {
  "Light World: Death Mountain",
  "Light World: Witch's Hut",
  "Light World: Kakariko Village",
  "Light World: Link's House",
  "Light World: South Shore",
  "Light World: Eastern Palace",
  "Light World: Desert of Mystery",
  "Light World: Lake Hylia",
};

static void PollFluteMenu(void) {
  // Flute menu is Module 14, submodule 10 (Module0E_0A_FluteMenu)
  bool in_flute_menu = (main_module_index == 14 && submodule_index == 10);

  if (in_flute_menu) {
    uint8 sel = choice_in_multiselect_box;
    if (sel != s_last_flute_selection) {
      if (sel < 8) {
        Accessibility_Speak(kFluteDestinations[sel], true);
      }
      s_last_flute_selection = sel;
    }
  } else {
    s_last_flute_selection = 0xFF;
  }
}

// ============================================================================
//  INVENTORY NARRATION
// ============================================================================

void Accessibility_OnMenuOpen(void) {
  uint8 item = hud_cur_item;
  const char *name = Accessibility_GetInventoryItemName(item);
  char msg[128];
  snprintf(msg, sizeof(msg), "Inventory. Selected: %s", name);
  Accessibility_Speak(msg, true);
  s_last_hud_item = item;
}

void Accessibility_OnMenuClose(void) {
  Accessibility_Speak("Menu closed", true);
}

void Accessibility_OnMenuItemChanged(int button_index, int new_item) {
  const char *name = Accessibility_GetInventoryItemName(new_item);
  const char *btn_label = "";
  switch (button_index) {
    case 1: btn_label = "X: "; break;
    case 2: btn_label = "L: "; break;
    case 3: btn_label = "R: "; break;
    default: btn_label = ""; break;
  }

  // For consumables, add count
  char count_str[32] = "";
  if (new_item == 4) { // Bombs
    snprintf(count_str, sizeof(count_str), " (%d)", link_item_bombs);
  } else if (new_item == 1) { // Bow → arrows
    snprintf(count_str, sizeof(count_str), " (%d arrows)", link_num_arrows);
  }

  char msg[128];
  snprintf(msg, sizeof(msg), "%s%s%s", btn_label, name, count_str);
  Accessibility_Speak(msg, true);
}

void Accessibility_OnBottleMenuOpen(void) {
  uint8 bi = link_item_bottle_index;
  if (bi >= 1 && bi <= 4) {
    uint8 content = link_bottle_info[bi - 1];
    const char *name = Accessibility_GetBottleContentName(content);
    char msg[64];
    snprintf(msg, sizeof(msg), "Bottle menu. Bottle %d: %s", bi, name);
    Accessibility_Speak(msg, true);
    s_last_bottle_index = bi;
  }
}

void Accessibility_OnBottleMenuItemChanged(int bottle_index) {
  if (bottle_index >= 1 && bottle_index <= 4) {
    uint8 content = link_bottle_info[bottle_index - 1];
    const char *name = Accessibility_GetBottleContentName(content);
    char msg[64];
    snprintf(msg, sizeof(msg), "Bottle %d: %s", bottle_index, name);
    Accessibility_Speak(msg, true);
  }
}

// ============================================================================
//  NAME LOOKUP FUNCTIONS
// ============================================================================

const char *Accessibility_GetInventoryItemName(int hud_item_id) {
  if (hud_item_id < 0 || hud_item_id > 24)
    return "Unknown";

  // For bottle items (new style), append content
  if (hud_item_id >= 21 && hud_item_id <= 24) {
    int bi = hud_item_id - 20; // 1-4
    if (bi >= 1 && bi <= 4 && link_bottle_info[bi - 1]) {
      return Accessibility_GetBottleContentName(link_bottle_info[bi - 1]);
    }
    return "Empty Bottle";
  }

  // Bow — specify type
  if (hud_item_id == 1) {
    switch (link_item_bow) {
      case 1: return "Bow";
      case 2: return "Bow (Silver Arrows)";
      case 3: return "Bow";
      default: return "Bow";
    }
  }

  // Boomerang — specify type
  if (hud_item_id == 2) {
    return link_item_boomerang == 2 ? "Red Boomerang" : "Blue Boomerang";
  }

  // Gloves (items 21-24 in old style are different, but in new style they're bottles)
  // Flute vs Shovel
  if (hud_item_id == 13) {
    return link_item_flute >= 2 ? "Flute" : "Flute";
  }
  if (hud_item_id == 16) {
    return "Shovel";
  }

  return kInventoryItemNames[hud_item_id];
}

const char *Accessibility_GetBottleContentName(int content_id) {
  if (content_id < 0 || content_id > 8)
    return "Unknown Bottle Content";
  return kBottleContentNames[content_id];
}

const char *Accessibility_GetSpriteTypeName(int sprite_type_id) {
  if (sprite_type_id < 0 || (size_t)sprite_type_id >= SPRITE_INFO_COUNT)
    return "Unknown";
  const char *name = kSpriteInfo[sprite_type_id].name;
  return name ? name : "Unknown";
}

const char *Accessibility_GetOverworldAreaName(int screen_index) {
  return GetOverworldName(screen_index);
}

const char *Accessibility_GetDungeonRoomName(int room_index) {
  // First check: is this actually a dungeon? cur_palace_index_x2 == 0xFF means
  // we're in a non-dungeon indoor area (house, shop, cave)
  uint8 palace = BYTE(cur_palace_index_x2);

  if (palace == 0xFF) {
    // Non-dungeon indoor area — look up by room ID
    const char *name = GetIndoorRoomName((uint16)room_index);
    if (name) return name;
    return "Indoor Area";
  }

  // It's a dungeon — use palace index
  int dungeon_idx = palace / 2;
  if (dungeon_idx < 14)
    return kDungeonNames[dungeon_idx];

  return "Dungeon";
}

// ============================================================================
//  OBJECT SCANNING
// ============================================================================

static int GetSpriteWorldX(int k) {
  return (sprite_x_hi[k] << 8) | sprite_x_lo[k];
}

static int GetSpriteWorldY(int k) {
  return (sprite_y_hi[k] << 8) | sprite_y_lo[k];
}

static bool IsSpriteActive(int k) {
  // sprite_state values: 0=dead/unused, >=1 various active states
  // States 9 and 10 are common active states
  return sprite_state[k] != 0;
}

static int DistanceToLink(int wx, int wy) {
  int dx = wx - (int)link_x_coord;
  int dy = wy - (int)link_y_coord;
  return abs(dx) + abs(dy); // Manhattan distance
}

static void AddChestsToScanList(void);

static void RebuildScanList(void) {
  s_scan_count = 0;

  // DEBUG: dump all slots to file
  {
    FILE *dbgf = fopen("scan_debug.log", "w");
    if (dbgf) {
      fprintf(dbgf, "RebuildScanList: category=%d (%s) main_module=%d submodule=%d indoors=%d\n",
              s_current_category, kCategoryNames[s_current_category],
              main_module_index, submodule_index, player_is_indoors);
      fprintf(dbgf, "  Link pos=(%d,%d)\n", (int)link_x_coord, (int)link_y_coord);
      fprintf(dbgf, "  room_bounds_x: a0=%d b0=%d a1=%d b1=%d\n",
              room_bounds_x.a0, room_bounds_x.b0, room_bounds_x.a1, room_bounds_x.b1);
      fprintf(dbgf, "  room_bounds_y: a0=%d b0=%d a1=%d b1=%d\n",
              room_bounds_y.a0, room_bounds_y.b0, room_bounds_y.a1, room_bounds_y.b1);
      fprintf(dbgf, "  Sprites:\n");
      for (int i = 0; i < 16; i++) {
        fprintf(dbgf, "    [%d]: state=%d type=0x%02X(%d) pos=(%d,%d)",
                i, sprite_state[i], sprite_type[i], sprite_type[i],
                (sprite_x_hi[i]<<8)|sprite_x_lo[i],
                (sprite_y_hi[i]<<8)|sprite_y_lo[i]);
        if (sprite_state[i] != 0 && (size_t)sprite_type[i] < SPRITE_INFO_COUNT && kSpriteInfo[sprite_type[i]].name)
          fprintf(dbgf, " name='%s' cat=%d", kSpriteInfo[sprite_type[i]].name, kSpriteInfo[sprite_type[i]].category);
        fprintf(dbgf, "\n");
      }
      // Dump chest data
      int num_chests = dung_num_chests_x2 >> 1;
      fprintf(dbgf, "  Chests (count=%d):\n", num_chests);
      for (int i = 0; i < num_chests && i < 6; i++) {
        uint16 raw = dung_chest_locations[i];
        int tilemap_idx = (raw & 0x7FFF) >> 1;
        int cx = (tilemap_idx % 64) * 8;
        int cy = (tilemap_idx / 64) * 8;
        fprintf(dbgf, "    chest[%d]: raw=0x%04X tilemap=%d pos=(%d,%d) big=%d\n",
                i, raw, tilemap_idx, cx, cy, (raw & 0x8000) ? 1 : 0);
      }
      fclose(dbgf);
    }
  }

  // --- Scan sprites (enemies, NPCs, etc.) ---
  for (int k = 0; k < 16; k++) {
    if (!IsSpriteActive(k)) continue;

    uint8 type = sprite_type[k];
    if ((size_t)type >= SPRITE_INFO_COUNT) continue;
    if (kSpriteInfo[type].name == NULL) continue;
    // "All" category shows everything; otherwise filter by category
    if (s_current_category != kCat_All && kSpriteInfo[type].category != s_current_category) continue;

    int wx = GetSpriteWorldX(k);
    int wy = GetSpriteWorldY(k);

    if (s_scan_count < MAX_SCANNED) {
      ScannedObject *obj = &s_scan_list[s_scan_count];
      obj->sprite_index = k;
      obj->world_x = wx;
      obj->world_y = wy;
      obj->distance = DistanceToLink(wx, wy);
      obj->type_id = type;
      obj->label = kSpriteInfo[type].name;
      s_scan_count++;
    }
  }

  // --- Scan dungeon chests (tile-based, not sprites) ---
  if (player_is_indoors &&
      (s_current_category == kCat_Chests || s_current_category == kCat_All)) {
    AddChestsToScanList();
  }

  // Sort by distance (simple insertion sort)
  for (int i = 1; i < s_scan_count; i++) {
    ScannedObject tmp = s_scan_list[i];
    int j = i - 1;
    while (j >= 0 && s_scan_list[j].distance > tmp.distance) {
      s_scan_list[j + 1] = s_scan_list[j];
      j--;
    }
    s_scan_list[j + 1] = tmp;
  }
}

static void AddChestsToScanList(void) {
  int num_chests = dung_num_chests_x2 >> 1;

  // Chest tilemap positions are local to the room's 512x512 supertile.
  // Link's coordinates are in the dungeon supermap (16x16 grid of 512x512
  // supertiles). The supertile base = floor(link_pos / 512) * 512.
  int room_base_x = ((int)link_x_coord / 512) * 512;
  int room_base_y = ((int)link_y_coord / 512) * 512;

  for (int i = 0; i < num_chests && i < 6; i++) {
    uint16 raw = dung_chest_locations[i];
    if (raw == 0) continue;  // already opened or invalid

    int tilemap_idx = (raw & 0x7FFF) >> 1;
    int cx = room_base_x + (tilemap_idx % 64) * 8;
    int cy = room_base_y + (tilemap_idx / 64) * 8;

    if (s_scan_count < MAX_SCANNED) {
      ScannedObject *obj = &s_scan_list[s_scan_count];
      obj->sprite_index = -1;  // not a sprite
      obj->world_x = cx;
      obj->world_y = cy;
      obj->distance = DistanceToLink(cx, cy);
      obj->type_id = 0xFF;
      obj->label = (raw & 0x8000) ? "Big Chest" : "Chest";
      s_scan_count++;
    }
  }
}

static const char *GetDirectionName(int dx, int dy) {
  if (abs(dx) < 8 && abs(dy) < 8) return "here";
  // Cardinal + intercardinal
  if (abs(dx) > abs(dy) * 2) return dx > 0 ? "east" : "west";
  if (abs(dy) > abs(dx) * 2) return dy > 0 ? "south" : "north";
  if (dx > 0 && dy < 0) return "northeast";
  if (dx > 0 && dy > 0) return "southeast";
  if (dx < 0 && dy < 0) return "northwest";
  return "southwest";
}

void Accessibility_CategoryNext(void) {
  s_current_category = (s_current_category + 1) % kCat_COUNT;
  RebuildScanList();
  s_scan_cursor = -1;
  char msg[64];
  snprintf(msg, sizeof(msg), "%s: %d found", kCategoryNames[s_current_category], s_scan_count);
  Accessibility_Speak(msg, true);
}

void Accessibility_CategoryPrev(void) {
  s_current_category = (s_current_category + kCat_COUNT - 1) % kCat_COUNT;
  RebuildScanList();
  s_scan_cursor = -1;
  char msg[64];
  snprintf(msg, sizeof(msg), "%s: %d found", kCategoryNames[s_current_category], s_scan_count);
  Accessibility_Speak(msg, true);
}

// Build a directional string like "south 5, east 18" from dx/dy pixel deltas.
// ALttP: +X = east (right), +Y = south (down)
static void FormatDirectionalSteps(char *buf, int bufsize, int dx, int dy) {
  int sx = abs(dx) / 8;  // east-west steps
  int sy = abs(dy) / 8;  // north-south steps
  const char *ns = dy < 0 ? "north" : "south";
  const char *ew = dx < 0 ? "west" : "east";

  if (sx <= 1 && sy <= 1)
    snprintf(buf, bufsize, "right here");
  else if (sy <= 1)
    snprintf(buf, bufsize, "%s %d", ew, sx);
  else if (sx <= 1)
    snprintf(buf, bufsize, "%s %d", ns, sy);
  else
    snprintf(buf, bufsize, "%s %d, %s %d", ns, sy, ew, sx);
}

// Speech format: "{name}, {directional steps}, {position} of {total}"
// e.g. "Chest, south 5, east 18, 1 of 3"
// StepSize = 8 pixels (one visible footstep), matching LADX convention
static void SpeakCurrentScanItem(void) {
  if (s_scan_count == 0) {
    Accessibility_Speak("No objects in this category", true);
    return;
  }
  ScannedObject *obj = &s_scan_list[s_scan_cursor];
  int dx = obj->world_x - (int)link_x_coord;
  int dy = obj->world_y - (int)link_y_coord;

  // Set nav target (persists for K/P direction queries)
  s_nav_target_x = obj->world_x;
  s_nav_target_y = obj->world_y;
  s_nav_target_label = obj->label;

  char dir[64];
  FormatDirectionalSteps(dir, sizeof(dir), dx, dy);

  char msg[256];
  snprintf(msg, sizeof(msg), "%s, %s, %d of %d",
           obj->label, dir, s_scan_cursor + 1, s_scan_count);
  Accessibility_Speak(msg, true);
}

void Accessibility_ScanNext(void) {
  RebuildScanList();
  if (s_scan_count == 0) {
    Accessibility_Speak("No objects in this category", true);
    return;
  }
  s_scan_cursor = (s_scan_cursor + 1) % s_scan_count;
  SpeakCurrentScanItem();
}

void Accessibility_ScanPrev(void) {
  RebuildScanList();
  if (s_scan_count == 0) {
    Accessibility_Speak("No objects in this category", true);
    return;
  }
  s_scan_cursor = (s_scan_cursor - 1 + s_scan_count) % s_scan_count;
  SpeakCurrentScanItem();
}

// ============================================================================
//  NAVIGATION DIRECTIONS (compass-based, no A* for now)
// ============================================================================

void Accessibility_SpeakNavDirections(void) {
  if (s_nav_target_x < 0 || s_nav_target_label == NULL) {
    Accessibility_Speak("No target selected. Scan for objects first.", true);
    return;
  }

  int dx = s_nav_target_x - (int)link_x_coord;
  int dy = s_nav_target_y - (int)link_y_coord;

  char dir[64];
  FormatDirectionalSteps(dir, sizeof(dir), dx, dy);

  char msg[256];
  snprintf(msg, sizeof(msg), "%s, %s", s_nav_target_label, dir);
  Accessibility_Speak(msg, true);
}

// ============================================================================
//  HEALTH / STATUS
// ============================================================================

void Accessibility_SpeakHealth(void) {
  int cur = link_health_current;
  int max = link_health_capacity;
  // Health is in units of 4 per heart
  int hearts = cur / 8;
  int half = (cur % 8) >= 4 ? 1 : 0;
  int max_hearts = max / 8;

  char msg[128];
  if (half)
    snprintf(msg, sizeof(msg), "Health: %d and a half hearts out of %d", hearts, max_hearts);
  else
    snprintf(msg, sizeof(msg), "Health: %d hearts out of %d", hearts, max_hearts);

  // Append magic if available
  int magic = link_magic_power;
  if (link_magic_consumption) {
    char magic_str[32];
    snprintf(magic_str, sizeof(magic_str), ". Magic: %d", magic);
    strcat(msg, magic_str);
  }

  // Rupees
  char rupee_str[32];
  snprintf(rupee_str, sizeof(rupee_str), ". Rupees: %d", link_rupees_actual);
  strcat(msg, rupee_str);

  Accessibility_Speak(msg, true);
}

// ============================================================================
//  LOCATION ANNOUNCEMENT
// ============================================================================

void Accessibility_SpeakLocation(void) {
  char msg[160];
  if (player_is_indoors) {
    uint16 room = dungeon_room_index;
    const char *name = Accessibility_GetDungeonRoomName(room);
    uint8 palace = BYTE(cur_palace_index_x2);
    if (palace != 0xFF) {
      uint8 floor = dung_cur_floor;
      snprintf(msg, sizeof(msg), "%s, floor %d", name, floor);
    } else {
      snprintf(msg, sizeof(msg), "%s", name);
    }
  } else {
    uint16 screen = overworld_screen_index;
    const char *name = Accessibility_GetOverworldAreaName(screen);
    snprintf(msg, sizeof(msg), "%s", name);
  }
  Accessibility_Speak(msg, true);
}

// ============================================================================
//  CURRENT TARGET INFO (K key — Pokemon Access style)
//  Speaks what the currently selected scan target is, with distance and
//  direction, without needing to re-scan.
// ============================================================================

void Accessibility_SpeakCurrentTarget(void) {
  if (s_scan_cursor < 0 || s_scan_count == 0) {
    Accessibility_Speak("No target selected. Press F1 to scan.", true);
    return;
  }

  // Refresh distance in case Link moved
  ScannedObject *obj = &s_scan_list[s_scan_cursor];
  int dx = obj->world_x - (int)link_x_coord;
  int dy = obj->world_y - (int)link_y_coord;

  // Update nav target
  s_nav_target_x = obj->world_x;
  s_nav_target_y = obj->world_y;
  s_nav_target_label = obj->label;

  char dir[64];
  FormatDirectionalSteps(dir, sizeof(dir), dx, dy);

  char msg[256];
  snprintf(msg, sizeof(msg), "%s, %s, %d of %d",
           obj->label, dir, s_scan_cursor + 1, s_scan_count);
  Accessibility_Speak(msg, true);
}

// ============================================================================
//  SURROUNDINGS (E key — reads tiles around the player in 4 directions)
//  Reports what tile type is adjacent in each cardinal direction.
// ============================================================================

void Accessibility_SpeakSurroundings(void) {
  // Read tile attributes in 4 cardinal directions from Link's position
  uint16 lx = link_x_coord;
  uint16 ly = link_y_coord;
  uint16 mask = tilemap_location_calc_mask ? tilemap_location_calc_mask : 0x1f8;

  // Offsets: 16 pixels (one tile) in each direction
  static const struct { int dx; int dy; const char *name; } dirs[] = {
    { 0, -16, "North" },
    { 16, 0, "East" },
    { 0, 16, "South" },
    { -16, 0, "West" },
  };

  char msg[320];
  size_t len = 0;
  msg[0] = 0;

  for (int i = 0; i < 4; i++) {
    uint16 tx = ((lx + dirs[i].dx) & mask) >> 3;
    uint16 ty = (ly + dirs[i].dy) & mask;
    uint8 attr;

    if (!player_is_indoors) {
      attr = Overworld_GetTileAttributeAtLocation(tx, ty);
    } else {
      uint16 offs = (ty & ~7) * 8 + (tx & 63) + (link_is_on_lower_level ? 0x1000 : 0);
      attr = dung_bg2_attr_table[offs];
    }

    // Reuse the tile label logic from main.c — inline a minimal version
    const char *label;
    switch (attr) {
    case 0x08: case 0x0b: label = "Deep water"; break;
    case 0x09: label = "Shallow water"; break;
    case 0x20: case 0xb0: case 0xb1: case 0xb2: case 0xb3: case 0xb4:
    case 0xb5: case 0xb6: case 0xb7: case 0xb8: case 0xb9: case 0xba:
    case 0xbb: case 0xbc: case 0xbd: label = "Pit"; break;
    case 0x40: case 0x04: label = "Grass"; break;
    case 0x44: case 0x0d: label = "Spikes"; break;
    case 0x0e: case 0x0f: label = "Ice"; break;
    case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2c: case 0x2d:
    case 0x2e: case 0x2f: label = "Ledge"; break;
    case 0x01: case 0x02: case 0x03: case 0x26: case 0x43: label = "Wall"; break;
    case 0x1d: case 0x1e: case 0x1f: case 0x22: case 0x30: case 0x31:
    case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
    case 0x3d: case 0x3e: case 0x3f: label = "Stairs"; break;
    case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d:
    case 0x63: label = "Chest"; break;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55:
    case 0x56: label = "Liftable"; break;
    case 0x00: label = "Floor"; break;
    default: label = "Floor"; break;
    }

    int written = snprintf(msg + len, sizeof(msg) - len, "%s%s: %s",
                           len > 0 ? ". " : "", dirs[i].name, label);
    if (written > 0) len += written;
  }

  Accessibility_Speak(msg, true);
}
