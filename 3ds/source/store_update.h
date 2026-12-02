#pragma once
#include "common.h"
typedef enum {
    UPDATE_CHECKING,
    UPDATE_CURRENT,
    UPDATE_OFFLINE,
    UPDATE_DOWNLOADING,
    UPDATE_INSTALLING,
    UPDATE_DONE,
    UPDATE_FAILED,
    UPDATE_AVAILABLE,
    UPDATE_DECLINED
} StoreUpdateState;
// Main thread starts/polls; one worker owns transport and staged files.
void store_update_start(const char *executable);
StoreUpdateState store_update_state(void);
// Kept for callers; the check has no startup deadline any more (it runs in the background).
void store_update_poll(void);
// Settings → Check for updates. Ignored while a check, an offer or an update is in progress.
void store_update_check(void);
// Increases with every check: an offer the user closed is shown again only by a new check.
int store_update_serial(void);
// The personal edition never updates itself (the public CIA would replace it).
bool store_update_personal(void);
float store_update_progress(void);
// Bytes of the current transfer, for speed and remaining time on the main thread.
void store_update_bytes(uint32_t *received, uint32_t *total);
// Valid after acquiring UPDATE_AVAILABLE. Remains immutable until shutdown.
const char *store_update_version(void);
// Main thread: the worker cannot download/install before one explicit decision.
bool store_update_decide(bool accept);
void store_update_stop(void);
void store_update_exit(void);
// Called only after UPDATE_DONE and the exit fade, before normal teardown.
void store_update_restart(void);
