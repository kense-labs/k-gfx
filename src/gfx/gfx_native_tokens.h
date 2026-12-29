#ifndef K_GFX_NATIVE_TOKENS_H
#define K_GFX_NATIVE_TOKENS_H

#include <stdint.h>

// Private to the platform adapter's single recording thread. All object
// classes and drawables share a sequence. Never reset it on device recovery.
// Keep legacy slot numbers out of the public namespace.
static uint32_t native_last_token = 1024;
static uint16_t native_slot_hint[2048];

static int native_token_available(void) {
    return native_last_token != UINT32_MAX;
}

// Callers check availability before allocating a native object. Publish only
// after successful creation. Slot liveness and ownership are checked separately.
static uint32_t native_issue_token(uint32_t *tokens, int slot) {
    if (!native_token_available()) return 0;
    uint32_t token = ++native_last_token;
    tokens[slot] = token;
    native_slot_hint[token % 2048] = (uint16_t)slot;
    return token;
}

static int native_token_index(const uint32_t *tokens, int count, uint32_t token) {
    if (!token || token > native_last_token) return -1;
    // The hint may have been displaced by an unrelated allocation.
    int slot = native_slot_hint[token % 2048];
    if (slot < count && tokens[slot] == token) return slot;
    for (int i = 0; i < count; ++i)
        if (tokens[i] == token) return i;
    return -1;
}
#endif
