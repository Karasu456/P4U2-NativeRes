// The in-game settings menu (menu.cpp) as nativeres.c sees it.
#pragma once

typedef struct {
    int enabled;
    int resW, resH;                // explicit render size, 0 = the game's resolution setting
    int spriteFilter;              // 0 off, 1 sharp, 2 smooth, 3 xBR, 4 pixel-perfect
    int pixelScale;                // pixel-perfect block size, 0 = auto (output height / 720)
    int menuKey;                   // Windows virtual-key code, 0 = no menu
} Settings;

typedef struct {
    const char *version;
    unsigned natW, natH, w, h;     // what the game thinks it renders at, and what it really does
    int saved;                     // result of the last save: 0 none yet, 1 done, -1 failed
} MenuInfo;

enum { MENU_SAVE = 1, MENU_CLOSE = 2 };

#ifdef __cplusplus
extern "C" {
#endif
// Draw one frame of the menu into the back buffer. o holds the device's own
// methods, so nothing here goes through our hooks. Edits only *s, a copy.
int  menu_frame(IDirect3DDevice9Ex *dev, const IDirect3DDevice9ExVtbl *o, HWND win, const MenuInfo *info, Settings *s);
void menu_free_graphics(void);                     // before a reset, or when the device goes away
void menu_close(void);                             // free everything
int  menu_holds(const IDirect3DDevice9Ex *dev);    // how many references to this device the menu has
#ifdef __cplusplus
}
#endif
