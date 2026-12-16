// Just what engine/runtime/paths.c uses from SDL3, for host tests without SDL installed (tests/paths_nonascii_test.c).
#pragma once
typedef struct SDL_Window SDL_Window;
typedef struct SDL_Surface SDL_Surface;
#define SDL_MESSAGEBOX_ERROR 0x10
static inline int SDL_ShowSimpleMessageBox(unsigned flags, const char *title, const char *msg, SDL_Window *w) {
    (void)flags, (void)title, (void)msg, (void)w;
    return 0;
}
static inline SDL_Surface *SDL_LoadPNG(const char *path) { (void)path; return 0; }
static inline void SDL_SetWindowIcon(SDL_Window *w, SDL_Surface *s) { (void)w, (void)s; }
static inline void SDL_DestroySurface(SDL_Surface *s) { (void)s; }
