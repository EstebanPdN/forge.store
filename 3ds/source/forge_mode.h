#pragma once
#include <stdbool.h>
#include <jansson.h>

#ifndef FORGE_FACTORY_ACTIVATION
#define FORGE_FACTORY_ACTIVATION 0
#endif

typedef enum { FORGE_LOCKED, FORGE_CHECKING, FORGE_ENABLED, FORGE_INVALID, FORGE_STORAGE_ERROR } ForgeModeState;
void forge_mode_init(void);
void forge_mode_pump(void);
void forge_mode_exit(void);
bool forge_mode_unlock(const char *code);
bool forge_mode_enabled(void);
ForgeModeState forge_mode_state(void);
unsigned forge_mode_derivation_ms(void); // completed KDF timing, no secret material
// Main-thread owned snapshot. Never mutates the public catalog or logs URLs.
json_t *forge_mode_build(const char *app_id); // borrowed authenticated release, NULL when locked
json_t *forge_mode_data(const char *app_id); // borrowed personal file steps
json_t *forge_mode_plan(const char *app_id, json_t *base);
// files=false: only the app itself (CIA or 3DSX), without the personal data files.
json_t *forge_mode_plan_files(const char *app_id, json_t *base, bool files);
/** The unlocked manifest carries personal data files for this format. */
bool forge_mode_has_files(const char *app_id, bool cia);
