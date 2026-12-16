// Windows twin of tests/paths_nonascii_test.c: engine start-up paths (engine/runtime/paths.c, engine 0135 Windows
// branch: wide calls, plat_narrow_path) linked with the real Windows platform layer (runtime/platform/windows.c) and
// the .exe's UTF-8 code page manifest (runtime/platform/windows.rc), with a data folder named "Zelda Ü 日本".
// Built with MinGW and run under Wine by scripts/test-windows-paths.py, one case per process (no fork on Windows):
//   paths_windows_test <case>     (in a fresh, empty working folder)
// A case prints "ok <case>" and exits 0; the refusal cases end in the engine's own exit(1), checked by the script.
// No game files, SDL (tests/stubs) or GPU.
#include <windows.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "paths.h"
#include "platform.h"

#define NAME "Zelda \xc3\x9c \xe6\x97\xa5\xe6\x9c\xac"  // "Zelda Ü 日本" as UTF-8 bytes
#define WNAME L"Zelda Ü 日本"
#define WN 2048

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d %s (Win32 error %lu)\n", __FILE__, __LINE__, #x, \
                                          GetLastError()); exit(2); } } while (0)

// What windows.c links against from the rest of the runtime (crash reporting only; never reached here).
bool rt_fault_watch(uint64_t fault_addr, uint64_t host_pc) { (void)fault_addr, (void)host_pc; return false; }
void rt_fault_report(const char *what, uint64_t fault_addr, uint64_t host_pc, uint64_t host_lr) {
    (void)fault_addr, (void)host_pc, (void)host_lr;
    fprintf(stderr, "unexpected fault: %s\n", what);
    abort();
}
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset) { (void)pc, (void)offset; return NULL; }

static wchar_t g_base[WN];  // the case's working folder at start
static bool g_utf8;         // the process code page is UTF-8 (the manifest was honoured)

static bool wis_dir(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool wexists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

// Canonical long form of an existing path, no trailing separator.
static void canon(const wchar_t *p, wchar_t *out) {
    wchar_t full[WN];
    DWORD n = GetFullPathNameW(p, WN, full, NULL);
    CHECK(n && n < WN);
    n = GetLongPathNameW(full, out, WN);
    CHECK(n && n < WN);
    size_t len = wcslen(out);
    while (len > 3 && (out[len - 1] == L'\\' || out[len - 1] == L'/')) out[--len] = 0;
}
static bool same_wpath(const wchar_t *a, const wchar_t *b) {
    wchar_t ca[WN], cb[WN];
    canon(a, ca);
    canon(b, cb);
    return _wcsicmp(ca, cb) == 0;
}
// A narrow runtime path (process code page) back to wide, as the CRT reads it.
static void widen(const char *s, wchar_t *out) { CHECK(MultiByteToWideChar(CP_ACP, 0, s, -1, out, WN) > 0); }
static bool same_path(const char *narrow, const wchar_t *wide) {
    wchar_t w[WN];
    widen(narrow, w);
    return wexists(w) && same_wpath(w, wide);
}
static bool ascii(const char *s) {
    for (; *s; s++) if ((unsigned char)*s >= 0x80) return false;
    return true;
}

static void wtouch(const wchar_t *path) {
    FILE *f = _wfopen(path, L"wb");
    CHECK(f);
    fputs("x", f);
    fclose(f);
}
static void touch(const char *path) {  // narrow, relative to the working folder, as the runtime opens its files
    FILE *f = fopen(path, "wb");
    CHECK(f);
    fputs("x", f);
    fclose(f);
}

static void set_root(const wchar_t *v) { CHECK(SetEnvironmentVariableW(L"LARECOMP_DATA_ROOT", v)); }  // (as _wputenv)

static void check_cwd(const wchar_t *want) {
    wchar_t cwd[WN];
    CHECK(_wgetcwd(cwd, WN));
    CHECK(same_wpath(cwd, want));
}

// The launcher's LARECOMP_DATA_ROOT: a folder that does not exist yet, nested, with spaces and non-ASCII and a
// trailing separator. A save written by its relative name lands there; guarded game-file removal works under it.
static void env_root(void) {
    wchar_t want[WN], saved[WN];
    swprintf(want, WN, L"%ls\\" WNAME L"\\Saves and seeds\\", g_base);
    set_root(want);
    rt_paths_init();
    CHECK(wis_dir(want));
    check_cwd(want);
    CHECK(!rt_dev_mode());
    CHECK(same_path(rt_data_root(), want));
    if (g_utf8) CHECK(strstr(rt_data_root(), "\\" NAME "\\Saves and seeds"));  // bytes as typed, no code page loss
    else printf("note: process code page %u, not UTF-8: data root as %s\n", GetACP(), rt_data_root());
    touch("wiiking2.sav.test");
    swprintf(saved, WN, L"%ls\\wiiking2.sav.test", want);
    CHECK(wexists(saved));
    CHECK(_mkdir("extracted") == 0 && _mkdir("extracted\\romfs") == 0);
    touch("extracted\\romfs\\file.bin");
    touch("extracted\\.gamebuild");
    char game[1100];
    snprintf(game, sizeof game, "%s\\extracted", rt_data_root());
    CHECK(rt_game_files_size(game) == 2);
    // plat_remove_tree reads its path as UTF-8: the narrow root must be UTF-8 or ASCII (an 8.3 short name) for this.
    if (g_utf8 || ascii(rt_data_root())) {
        CHECK(rt_remove_game_files(game));
        CHECK(!wexists(L"extracted"));
    } else {
        printf("skipped: guarded removal (narrow root neither UTF-8 nor ASCII)\n");
    }
    CHECK(wexists(saved));  // saves stay
}

// Dev / portable mode: started from a non-ASCII folder that has extracted/; that folder is the data root.
static void portable_root(void) {
    wchar_t start[WN], tool[WN];
    swprintf(start, WN, L"%ls\\" WNAME L" portable", g_base);
    CHECK(CreateDirectoryW(start, NULL) && _wchdir(start) == 0 && _mkdir("extracted") == 0);
    swprintf(tool, WN, L"%ls\\tools.txt", start);
    wtouch(tool);
    rt_paths_init();
    CHECK(rt_dev_mode());
    check_cwd(start);
    CHECK(same_path(rt_data_root(), start));
    char out[1100];
    CHECK(rt_resource(NULL, "tools.txt", out, sizeof out));  // found relative to the non-ASCII start folder
    CHECK(same_path(out, tool));
}

// No LARECOMP_DATA_ROOT, no extracted/: the .exe's own folder (the script copies the .exe into "Zelda Ü 日本 program"
// with an icon.png) is the data root, and shipped files are found next to it (plat_exe_path).
static void exe_root(void) {
    wchar_t exe[WN], icon[WN], saved[WN];
    DWORD n = GetModuleFileNameW(NULL, exe, WN);
    CHECK(n && n < WN);
    *wcsrchr(exe, L'\\') = 0;
    CHECK(wcsstr(exe, WNAME L" program"));
    rt_paths_init();
    CHECK(!rt_dev_mode());
    check_cwd(exe);
    CHECK(same_path(rt_data_root(), exe));
    char out[1100];
    CHECK(rt_resource("icon.png", NULL, out, sizeof out));
    swprintf(icon, WN, L"%ls\\icon.png", exe);
    CHECK(same_path(out, icon));
    touch("wiiking2.sav.test");
    swprintf(saved, WN, L"%ls\\wiiking2.sav.test", exe);
    CHECK(wexists(saved));
}

// Refusal cases: rt_paths_init ends the process with exit(1) and the message; atexit checks what is left behind.
static wchar_t g_first[WN];
static void nothing_made(void) {
    if (!wexists(g_first)) printf("nothing created\n");
    fflush(stdout);
}

// A data root that cannot be created (a file where a folder is needed).
static void unwritable_root(void) {
    wchar_t blocker[WN], root[WN];
    swprintf(blocker, WN, L"%ls\\" WNAME L" file", g_base);
    wtouch(blocker);
    swprintf(root, WN, L"%ls\\Saves", blocker);
    swprintf(g_first, WN, L"%ls", root);
    set_root(root);
    atexit(nothing_made);
    fflush(stdout);
    rt_paths_init();
    printf("FAIL: start-up went on with an unwritable data folder\n");
    exit(2);
}

// LARECOMP_DATA_ROOT of 1500 UTF-16 units: refused (exit 1), no part of it created, not cut short.
static void long_env_root(void) {
    wchar_t root[WN];
    swprintf(g_first, WN, L"%ls\\" WNAME L" long env", g_base);
    size_t n = (size_t)swprintf(root, WN, L"%ls", g_first);
    while (n < 1500) n += (size_t)swprintf(root + n, WN - n, L"\\" WNAME L" deep");
    root[1500] = 0;
    set_root(root);
    atexit(nothing_made);
    fflush(stdout);
    rt_paths_init();
    printf("FAIL: start-up went on with a %zu-unit data folder path\n", wcslen(root));
    exit(2);
}

static const struct { const char *name; void (*run)(void); } CASES[] = {
    {"env_root", env_root}, {"portable_root", portable_root}, {"exe_root", exe_root},
    {"unwritable_root", unwritable_root}, {"long_env_root", long_env_root},
};

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2) {
        fprintf(stderr, "usage: paths_windows_test <case>\n");
        return 2;
    }
    g_utf8 = GetACP() == CP_UTF8;
    printf("process code page %u%s\n", GetACP(), g_utf8 ? " (UTF-8)" : "");
    CHECK(_wgetcwd(g_base, WN));
    size_t len = wcslen(g_base);
    if (len && g_base[len - 1] == L'\\') g_base[len - 1] = 0;
    SetEnvironmentVariableW(L"LARECOMP_DATA_ROOT", NULL);  // (the script also leaves it out)
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++)
        if (!strcmp(argv[1], CASES[i].name)) {
            CASES[i].run();
            printf("ok %s\n", CASES[i].name);
            return 0;
        }
    fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
