/* Polylab Studio: the window's key and click events on a Mac (input.c says why). A local monitor sees
 * this application's own events only, before they are handled as usual; it needs no permission. */
#pragma clang diagnostic push /* the warnings of Apple's own headers */
#pragma clang diagnostic ignored "-Weverything"
#import <Cocoa/Cocoa.h>
#pragma clang diagnostic pop

/* studio.h can't be included beside Cocoa: raylib.h's names are taken there. */
typedef struct key_event {
    int key, repeat, shift, ctrl, super;
} key_event;
void input_push(key_event e);
void input_press(void);
int input_listen(void);

/* The keys Studio uses, by where they are on the keyboard as raylib has them: a Mac's key code and
 * raylib's KEY_* (letters and digits are their characters). */
static const struct {
    unsigned short code;
    int key;
} keys[] = {
    {0x0D, 'W'}, {0x0E, 'E'}, {0x07, 'X'}, {0x11, 'T'}, {0x1F, 'O'}, {0x04, 'H'}, {0x26, 'J'}, {0x28, 'K'}, {0x25, 'L'},
    {0x03, 'F'}, {0x0F, 'R'}, {0x0C, 'Q'}, {0x2C, '/'}, {0x2F, '.'}, {0x12, '1'}, {0x14, '3'}, {0x17, '5'}, {0x1A, '7'},
    {0x31, ' '}, {0x35, 256 /* escape */}, {0x7C, 262 /* right */}, {0x7B, 263 /* left */}, {0x7D, 264 /* down */},
    {0x7E, 265 /* up */}, {0x74, 266 /* page up */}, {0x79, 267 /* page down */}, {0x73, 268 /* home */}, {0x77, 269 /* end */},
    {0x53, 321 /* keypad 1 */}, {0x55, 323 /* 3 */}, {0x57, 325 /* 5 */}, {0x59, 327 /* 7 */}, {0x41, 330 /* . */},
};

int input_listen(void) {
    return [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown | NSEventMaskLeftMouseDown
                                                 handler:^NSEvent *(NSEvent *e) {
        if (e.type == NSEventTypeLeftMouseDown) { /* in the content: the title bar is the system's */
            NSView *v = e.window.contentView;
            if (v && NSPointInRect([v convertPoint:e.locationInWindow fromView:nil], v.bounds)) input_press();
        } else {
            NSEventModifierFlags m = e.modifierFlags;
            for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
                if (keys[i].code == e.keyCode)
                    input_push((key_event){keys[i].key, e.isARepeat, (m & NSEventModifierFlagShift) != 0,
                                           (m & NSEventModifierFlagControl) != 0, (m & NSEventModifierFlagCommand) != 0});
        }
        return e;
    }] != nil;
}
