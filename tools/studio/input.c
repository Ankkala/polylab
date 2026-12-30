/* Polylab Studio: keys and clicks as they happened.
 *
 * raylib tells once a frame which keys and buttons are down. A tap on a trackpad is over within a
 * frame, so its click was never seen, and neither was a quick tap on a key; and a modifier whose
 * release never came (another program took it) stays down, which made every arrow key a Cmd+arrow,
 * to the last step. So on a Mac the events themselves are listened to (input_mac.m): each key comes
 * with the modifiers that were down for it. Elsewhere raylib's state is what there is. */
#include "studio.h"

#include <string.h>

#define MAXKEYS 64
static struct {
    int live;                /* the events are listened to */
    key_event q[MAXKEYS];
    int n, at;               /* the queue: filled as a frame ends, read in the next */
    int clicks, clicked;     /* left presses since the last frame; there was one */
} I;

void input_init(void) {
    memset(&I, 0, sizeof I);
#ifdef __APPLE__
    I.live = input_listen();
#endif
}

void input_push(key_event e) {
    if (I.n < MAXKEYS) I.q[I.n++] = e;
}

void input_press(void) { I.clicks++; }

void input_frame(void) {
    int k;
    I.clicked = I.live ? I.clicks > 0 : IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    I.clicks = 0;
    if (I.live) return;
    I.n = I.at = 0;
    for (k = KEY_SPACE; k <= KEY_KB_MENU; k++) {
        key_event e;
        if (!IsKeyPressed(k) && !IsKeyPressedRepeat(k)) continue;
        e.key = k;
        e.repeat = !IsKeyPressed(k);
        e.shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
        e.ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
        e.super = IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER);
        input_push(e);
    }
}

int input_key(key_event *e) {
    if (I.at == I.n) {
        I.at = I.n = 0;
        return 0;
    }
    *e = I.q[I.at++];
    return 1;
}

int input_clicked(void) { return I.clicked; }
