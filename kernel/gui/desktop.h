#ifndef DESKTOP_H
#define DESKTOP_H

// Draw the desktop (wallpaper, taskbar, terminal window) and route the
// console into the terminal window. Needs gfx_init() to have succeeded.
void desktop_init(void);

// Call often: moves the mouse cursor, and redraws the taskbar clock
// whenever the second changes. Does nothing in text mode.
void desktop_tick(void);

// Entry point of the desktop's own kernel task (start it with task_create):
// calls desktop_tick 50 times a second, forever.
void desktop_task(void);

#endif