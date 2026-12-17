// src/core/actions.c: port actions (CONTRACTS 1.8, INPUTHOST_ABI 2). A port declares named actions (a warp, a cheat
// toggle, a stand-in's controls); each has a pad and a key binding per player, remappable through the binding, capture
// and label calls with control = INPUTHOST_ACTION(i), saved as bind_pad_act_<id> / bind_key_act_<id>. Groups turn sets
// of actions on and off: while a group is off its bindings do nothing and the game sees its controls untouched; while it
// is on, a WITHHOLD action hides its bound control from the game. With no action declared nothing here runs.
// SPDX-License-Identifier: MIT
#include <string.h>
#include "internal.h"

#define REPEAT_NS 250000000ull       // INPUTHOST_ACT_REPEAT: one more press every 250 ms while held

static int id_ok(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n >= sizeof(((IhAction *)0)->id)) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return 0;
    return 1;
}
static int label_ok(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n > 26) return 0;
    for (size_t i = 0; i < n; i++) if (s[i] < 0x20 || s[i] > 0x7e) return 0;
    return 1;
}

int ih__action_index(const InputhostInstance *ih, int c) {
    int i = c - INPUTHOST_ACTION_BASE;
    return i >= 0 && i < ih->nact ? i : -1;
}
int ih__action_from_id(const InputhostInstance *ih, const char *id) {
    for (int i = 0; id && i < ih->nact; i++) if (!strcmp(ih->act[i].id, id)) return i;
    return -1;
}
void ih__actions_reset(InputhostInstance *ih, int p, int dev_class) {
    for (int i = 0; i < ih->nact; i++) {
        if (dev_class == INPUTHOST_DEV_PAD) ih->act_pad[p][i] = ih->act[i].def_pad;
        else ih->act_key[p][i] = ih->act[i].def_key;
    }
}

// st_mu held, from ih__recompute: the actions' state from the game-side pad bits and the keys; WITHHOLD controls are
// taken out of *ghost and marked in ih->act_whk (keys) for the bindings loop.
void ih__actions_apply(InputhostInstance *ih, uint32_t *ghost, int masked, int (*key_on)(const InputhostInstance *, int)) {
    if (ih->act_whk_any) memset(ih->act_whk, 0, sizeof ih->act_whk), ih->act_whk_any = 0;
    if (!ih->nact) return;
    uint32_t held = 0, wh = 0;
    for (int i = 0; i < ih->nact; i++) {
        const IhAction *a = &ih->act[i];
        if (!(ih->act_groups >> a->group & 1)) continue;
        int h = ih->act_pad[0][i], k = ih->act_key[0][i];
        int on = !masked && ((h >= 0 && h < INPUTHOST_PADH_COUNT && (*ghost >> h & 1)) || (k > 0 && key_on(ih, k)));
        if (on) held |= 1u << i;
        if (a->flags & INPUTHOST_ACT_WITHHOLD) {
            if (h >= 0 && h < INPUTHOST_PADH_COUNT) wh |= 1u << h;
            if (k > 0 && k < INPUTHOST_KEY_COUNT) ih->act_whk[k] = 1, ih->act_whk_any = 1;
        }
    }
    *ghost &= ~wh;
    ih->act_latch &= held;                       // (held when its group came on: no press until released)
    held &= ~ih->act_latch;
    uint64_t now = ih__now(ih);
    uint32_t down = held & ~ih->act_held;
    for (int i = 0; i < ih->nact; i++) {
        if (down >> i & 1) ih->act_rep[i] = now + REPEAT_NS;
        else if ((held >> i & 1) && (ih->act[i].flags & INPUTHOST_ACT_REPEAT) && now >= ih->act_rep[i])
            down |= 1u << i, ih->act_rep[i] = now + REPEAT_NS;
    }
    ih->act_edges |= down;
    ih->act_held = held;
}

API InputhostErr inputhost_actions_declare(InputhostInstance *ih, const InputhostActionDesc *a, int n) {
    if (!ih || n < 0 || n > INPUTHOST_MAX_ACTIONS || (n && !a)) return INPUTHOST_E_INVALID;
    for (int i = 0; i < n; i++) {
        const InputhostActionDesc *d = &a[i];
        if (d->size < sizeof(InputhostActionDesc) || !id_ok(d->id) || !label_ok(d->label) || d->group > 31 ||
            (d->flags & ~(uint32_t)(INPUTHOST_ACT_REPEAT | INPUTHOST_ACT_WITHHOLD)) ||
            d->def_pad < -1 || d->def_pad >= INPUTHOST_PADH_COUNT || d->def_key < 0 || d->def_key >= INPUTHOST_KEY_COUNT)
            return INPUTHOST_E_INVALID;
        for (int j = 0; j < i; j++) if (!strcmp(a[j].id, d->id)) return INPUTHOST_E_INVALID;
    }
    ih__lock(&ih->st_mu);
    memset(ih->act, 0, sizeof ih->act);
    for (int i = 0; i < n; i++) {
        IhAction *x = &ih->act[i];
        snprintf(x->id, sizeof x->id, "%s", a[i].id);
        snprintf(x->label, sizeof x->label, "%s", a[i].label);
        x->def_pad = a[i].def_pad, x->def_key = a[i].def_key, x->flags = a[i].flags, x->group = a[i].group;
    }
    ih->nact = n;
    ih->act_held = ih->act_edges = ih->act_latch = 0;
    for (uint32_t p = 0; p < INPUTHOST_MAX_PLAYERS; p++)
        ih__actions_reset(ih, (int)p, INPUTHOST_DEV_PAD), ih__actions_reset(ih, (int)p, INPUTHOST_DEV_KEYBOARD);
    ih__log(ih, 2, "[inputhost] %d port action(s) declared\n", n);
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_action_group_enable(InputhostInstance *ih, uint32_t group, int on) {
    if (!ih || group > 31) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    uint32_t bit = 1u << group, was = ih->act_groups & bit;
    if (on && !was) {
        ih->act_groups |= bit;
        for (int i = 0; i < ih->nact; i++) if (ih->act[i].group == group) ih->act_latch |= 1u << i;
    } else if (!on && was) {
        ih->act_groups &= ~bit;
        for (int i = 0; i < ih->nact; i++)
            if (ih->act[i].group == group) ih->act_edges &= ~(1u << i), ih->act_latch &= ~(1u << i);
    }
    if (!on != !was) ih__log(ih, 3, "[inputhost] action group %u %s\n", group, on ? "on" : "off");
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_action_poll(InputhostInstance *ih, int player, uint32_t *pressed, uint32_t *held) {
    if (pressed) *pressed = 0;
    if (held) *held = 0;
    if (!ih) return INPUTHOST_E_INVALID;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    if (player > 0) return INPUTHOST_OK;   // (M1: only player 1 is driven)
    ih__lock(&ih->st_mu);
    ih__recompute(ih);                     // (repeats are due on the host clock)
    if (pressed) *pressed = ih->act_edges;
    if (held) *held = ih->act_held;
    ih->act_edges = 0;
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_action_info(InputhostInstance *ih, int player, int i, InputhostActionInfo *out) {
    if (!ih || !out || out->size < sizeof(InputhostActionInfo)) return INPUTHOST_E_INVALID;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    ih__lock(&ih->st_mu);
    InputhostErr r = INPUTHOST_E_LIMIT;
    if (i >= 0 && i < ih->nact) {
        uint32_t size = out->size;
        memset(out, 0, size);
        out->size = size;
        const IhAction *a = &ih->act[i];
        out->id = a->id, out->label = a->label, out->flags = a->flags, out->group = a->group;
        out->enabled = ih->act_groups >> a->group & 1;
        out->pad = ih->act_pad[player][i], out->key = ih->act_key[player][i];
        out->control = INPUTHOST_ACTION(i);
        r = INPUTHOST_OK;
    }
    ih__unlock(&ih->st_mu);
    return r;
}
