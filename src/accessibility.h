#pragma once
#include "types.h"
#include <stdbool.h>

// --- Core TTS (defined in main.c, declared in zelda_rtl.h) ---
// Accessibility_Speak(const char *text, bool interrupt)

// --- Initialization / Shutdown ---
void Accessibility_Init(void);
void Accessibility_Update(void);  // call once per frame after ZeldaRunFrame

// --- Inventory Narration ---
void Accessibility_OnMenuOpen(void);
void Accessibility_OnMenuClose(void);
void Accessibility_OnMenuItemChanged(int button_index, int new_item);
void Accessibility_OnBottleMenuOpen(void);
void Accessibility_OnBottleMenuItemChanged(int bottle_index);

// --- Navigation / Object Scanning ---
void Accessibility_ScanNext(void);      // next object in current category
void Accessibility_ScanPrev(void);      // previous object
void Accessibility_CategoryNext(void);  // next category
void Accessibility_CategoryPrev(void);  // previous category
void Accessibility_SpeakCurrentTarget(void);  // speak info about currently selected scan target
void Accessibility_SpeakNavDirections(void);   // compass directions + distance to selected target
void Accessibility_SpeakSurroundings(void);    // read tiles around the player
void Accessibility_SpeakHealth(void);
void Accessibility_SpeakLocation(void);

// --- Item name lookups ---
const char *Accessibility_GetInventoryItemName(int hud_item_id);
const char *Accessibility_GetBottleContentName(int content_id);
const char *Accessibility_GetSpriteTypeName(int sprite_type_id);
const char *Accessibility_GetOverworldAreaName(int screen_index);
const char *Accessibility_GetDungeonRoomName(int room_index);
