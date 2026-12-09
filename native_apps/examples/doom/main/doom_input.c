// Bruce platform backend for doomgeneric's DG_GetKey (see
// doomgeneric/doomgeneric.h). doomgeneric/i_input.c's I_GetEvent() drains
// this in a loop each tic and forwards whatever it gets straight into
// Doom's own event queue (D_PostEvent()) as both the key ID and, for
// keydown, the typed character -- see its TranslateKey(), which is a
// pass-through in this vendored copy, not the AT-scancode table its dead
// code suggests. That means the values handed back here need to already be
// in Doom's own vocabulary: either a doomkeys.h KEY_* constant for an
// action key, or a plain ASCII byte for a typed one (BRUCE_INPUT_KEY
// events, e.g. a physical keyboard's letter keys for cheat codes).
//
// A USB mouse is captured (input__capture_mouse()): its movement and buttons
// go to Doom as ev_mouse events, posted directly rather than through here.
//
// Bruce delivers one event per input__poll() call; DG_GetKey() is called in
// a tight loop by I_GetEvent() until it reports no event, so a single
// non-blocking poll per call is the right shape -- it naturally drains
// whatever is queued and then stops.

#include <stdbool.h>

#include "core_sdk/input.h"
#include "core_sdk/runtime.h"

#include "d_event.h"
#include "doomkeys.h"

/* m_menu.c's boolean; 4 bytes whichever doomtype.h variant compiled it. */
extern unsigned int menuactive;
/* g_game.c's walk/run thrust per tic; auto-walk lowers the walk entry while it holds forward. */
extern int forwardmove[2];

/* 3-button controls (encoder PREV/NEXT + SELECT): encoder detents and timed-bind SELECT arrive as an
 * instant press+release, which Doom would drop inside a single tic, so those become synthesized keys
 * held until a deadline. */
#define DOOM_TURN_HOLD_MS 120u
#define DOOM_TAP_HOLD_MS 80u
#define DOOM_DOUBLE_TAP_MS 400u
/* Auto-walk thrust; Doom's own walk speed is 0x19. */
#define DOOM_AUTO_WALK_SPEED 0x10

typedef struct {
    unsigned char key;
    bool down;
    uint64_t release_at;
} doom_held_key_t;

enum { HELD_TURN_LEFT, HELD_TURN_RIGHT, HELD_FIRE, HELD_USE, HELD_MENU_UP, HELD_MENU_DOWN, HELD_ENTER, HELD_COUNT };

static doom_held_key_t s_held[HELD_COUNT] = {
    [HELD_TURN_LEFT] = {.key = KEY_LEFTARROW},
    [HELD_TURN_RIGHT] = {.key = KEY_RIGHTARROW},
    [HELD_FIRE] = {.key = KEY_FIRE},
    [HELD_USE] = {.key = KEY_USE},
    [HELD_MENU_UP] = {.key = KEY_UPARROW},
    [HELD_MENU_DOWN] = {.key = KEY_DOWNARROW},
    [HELD_ENTER] = {.key = KEY_ENTER},
};

/* Pending synthesized key press, delivered on the next DG_GetKey() call. */
static int s_pending_press = -1;
static bool s_key_nav_down[128];
/* Doom key each keyboard letter pressed as, so its release matches even if the menu opened in between. */
static unsigned char s_key_game[128];
static bool s_walking;
static bool s_walk_down;
/* A click toggles walking at once; a second click inside the window undoes that and fires instead. */
static uint64_t s_click_ms;
static bool s_click_pending;
static int s_saved_walk_speed;

static void doom_hold(int index, uint32_t hold_ms) {
    doom_held_key_t *held = &s_held[index];
    held->release_at = runtime__now() + hold_ms;
    if (!held->down) s_pending_press = index;
}

/* Returns true when the event was consumed by the 3-button scheme. */
static bool doom_three_button(const bruce_input_event_t *event) {
    bool in_menu = menuactive != 0;
    if (event->code == BRUCE_INPUT_CODE_PREV || event->code == BRUCE_INPUT_CODE_NEXT) {
        if (event->action != BRUCE_INPUT_PRESS) return true;
        bool next = event->code == BRUCE_INPUT_CODE_NEXT;
        if (in_menu) {
            doom_hold(next ? HELD_MENU_DOWN : HELD_MENU_UP, DOOM_TAP_HOLD_MS);
        } else {
            doom_hold(next ? HELD_TURN_RIGHT : HELD_TURN_LEFT, DOOM_TURN_HOLD_MS);
        }
        return true;
    }
    if (event->code != BRUCE_INPUT_CODE_SELECT || event->type != BRUCE_INPUT_BUTTON) return false;
    if (event->action != BRUCE_INPUT_PRESS) return true;
    if (in_menu) {
        doom_hold(HELD_ENTER, DOOM_TAP_HOLD_MS);
        return true;
    }
    uint64_t now = runtime__now();
    s_walking = !s_walking;
    if (!s_click_pending || now - s_click_ms >= DOOM_DOUBLE_TAP_MS) {
        s_click_pending = true;
        s_click_ms = now;
        return true;
    }
    s_click_pending = false;
    doom_hold(HELD_FIRE, DOOM_TAP_HOLD_MS);
    s_held[HELD_USE].release_at = s_held[HELD_FIRE].release_at;
    return true;
}

/* Emits one due synthesized transition, if any. */
static bool doom_synth_key(int *pressed, unsigned char *key) {
    if (s_pending_press >= 0) {
        doom_held_key_t *held = &s_held[s_pending_press];
        s_pending_press = -1;
        held->down = true;
        *pressed = 1;
        *key = held->key;
        return true;
    }
    /* USE rides along with FIRE so a tap also opens doors and flips switches. */
    if (s_held[HELD_FIRE].down && !s_held[HELD_USE].down) {
        s_held[HELD_USE].down = true;
        *pressed = 1;
        *key = KEY_USE;
        return true;
    }
    bool want_walk = s_walking && menuactive == 0;
    if (want_walk != s_walk_down) {
        s_walk_down = want_walk;
        if (want_walk) {
            s_saved_walk_speed = forwardmove[0];
            forwardmove[0] = DOOM_AUTO_WALK_SPEED;
        } else {
            forwardmove[0] = s_saved_walk_speed;
        }
        *pressed = want_walk ? 1 : 0;
        *key = KEY_UPARROW;
        return true;
    }
    uint64_t now = runtime__now();
    for (int i = 0; i < HELD_COUNT; ++i) {
        if (s_held[i].down && now >= s_held[i].release_at) {
            s_held[i].down = false;
            *pressed = 0;
            *key = s_held[i].key;
            return true;
        }
    }
    return false;
}

/* A mouse has moved: it turns, so A and D strafe. */
static bool s_mouse_seen;

/* WASD moves and turns (strafes with a mouse), J fires, K, E or Space opens
 * doors and flips switches; only in game, so menus still take typed letters. */
static int doom_game_letter(int code) {
    switch (code | 0x20) {
        case 'w': return KEY_UPARROW;
        case 's': return KEY_DOWNARROW;
        case 'a': return s_mouse_seen ? KEY_STRAFE_L : KEY_LEFTARROW;
        case 'd': return s_mouse_seen ? KEY_STRAFE_R : KEY_RIGHTARROW;
        case 'j': return KEY_FIRE;
        case 'k':
        case 'e':
        case ' ': return KEY_USE;
        default: return 0;
    }
}

static int bruce_code_to_doom_key(int32_t code) {
    switch (code) {
        case BRUCE_INPUT_CODE_UP: return KEY_UPARROW;
        case BRUCE_INPUT_CODE_DOWN: return KEY_DOWNARROW;
        case BRUCE_INPUT_CODE_LEFT: return KEY_LEFTARROW;
        case BRUCE_INPUT_CODE_RIGHT: return KEY_RIGHTARROW;
        case BRUCE_INPUT_CODE_SELECT: return KEY_ENTER;
        case BRUCE_INPUT_CODE_BACK: return KEY_ESCAPE;
        case BRUCE_INPUT_CODE_MENU: return KEY_ESCAPE;
        case BRUCE_INPUT_CODE_BUTTON_A: return KEY_FIRE;
        case BRUCE_INPUT_CODE_BUTTON_B: return KEY_USE;
        case BRUCE_INPUT_CODE_BUTTON_X: return KEY_TAB;   /* automap */
        case BRUCE_INPUT_CODE_BUTTON_Y: return KEY_ENTER; /* menu confirm */
        case BRUCE_INPUT_CODE_BUTTON_L1: return KEY_STRAFE_L;
        case BRUCE_INPUT_CODE_BUTTON_R1: return KEY_STRAFE_R;
        case BRUCE_INPUT_CODE_BUTTON_L2: return '-'; /* zoom out (automap) */
        case BRUCE_INPUT_CODE_BUTTON_R2: return '='; /* zoom in (automap) */
        case BRUCE_INPUT_CODE_BUTTON_START: return KEY_ENTER;
        case BRUCE_INPUT_CODE_BUTTON_SELECT: return KEY_ESCAPE;
        default: return 0;
    }
}

/* A captured USB mouse: its movement over a tic summed into one ev_mouse,
 * since G_Responder keeps only the last one's. Doom's own bindings apply:
 * left fires, right strafes, middle walks; in menus it moves and picks. */
static int s_mouse_dx, s_mouse_dy, s_mouse_buttons;
static bool s_mouse_pending;

static void doom_mouse(const bruce_input_event_t *event) {
    s_mouse_seen = true;
    s_mouse_dx += event->x;
    s_mouse_dy += event->y;
    s_mouse_buttons = event->value;
    s_mouse_pending = true;
}

static void doom_post_mouse(void) {
    if (!s_mouse_pending) return;
    /* Doom's Y is forward: the mouse pushed away, up the screen. */
    event_t event = {.type = ev_mouse, .data1 = s_mouse_buttons, .data2 = s_mouse_dx, .data3 = -s_mouse_dy};
    D_PostEvent(&event);
    s_mouse_dx = s_mouse_dy = 0;
    s_mouse_pending = false;
}

int DG_GetKey(int *pressed, unsigned char *key) {
    static bool mouse_captured;
    if (!mouse_captured) mouse_captured = input__capture_mouse(true) == BRUCE_OK;
    if (doom_synth_key(pressed, key)) return 1;

    bruce_input_event_t event;
    if (input__poll(&event) != BRUCE_OK) {
        doom_post_mouse();
        return 0;
    }
    if (event.type == BRUCE_INPUT_MOUSE) {
        doom_mouse(&event);
        return DG_GetKey(pressed, key);
    }
    /* The mouse wheel has no job here; reading on keeps the tic's movement. */
    if (event.type == BRUCE_INPUT_ENCODER &&
        (event.code == BRUCE_INPUT_CODE_UP || event.code == BRUCE_INPUT_CODE_DOWN)) {
        return DG_GetKey(pressed, key);
    }
    if (event.action != BRUCE_INPUT_PRESS && event.action != BRUCE_INPUT_RELEASE) return 0;
    if (doom_three_button(&event)) return doom_synth_key(pressed, key) ? 1 : DG_GetKey(pressed, key);

    int doom_key;
    if (event.type == BRUCE_INPUT_KEY) {
        int code = event.code & 0x7F;
        /* Keyboard nav keys (ESC, Fn+arrows) press with value -1 but release as their plain character. */
        bool nav = event.action == BRUCE_INPUT_PRESS ? event.value == -1 : s_key_nav_down[code];
        s_key_nav_down[code] = nav && event.action == BRUCE_INPUT_PRESS;
        if (nav) {
            doom_key = bruce_code_to_doom_key(event.code);
        } else if (code == '\n') {
            doom_key = KEY_ENTER;
        } else if (event.action == BRUCE_INPUT_PRESS) {
            int game = menuactive == 0 ? doom_game_letter(code) : 0;
            s_key_game[code] = (unsigned char)game;
            doom_key = game != 0 ? game : code;
        } else {
            doom_key = s_key_game[code] != 0 ? s_key_game[code] : code;
            s_key_game[code] = 0;
        }
    } else if (event.type == BRUCE_INPUT_BUTTON) {
        doom_key = bruce_code_to_doom_key(event.code);
    } else {
        return 0;
    }
    if (doom_key == 0) return 0;

    *pressed = event.action == BRUCE_INPUT_PRESS ? 1 : 0;
    *key = (unsigned char)doom_key;
    return 1;
}
