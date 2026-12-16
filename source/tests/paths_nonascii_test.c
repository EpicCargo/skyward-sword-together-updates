// Engine start-up paths (engine/runtime/paths.c, engine 0135) with a data folder whose name holds spaces and
// non-ASCII text ("Zelda Ü 日本"): LARECOMP_DATA_ROOT (as the launcher passes it), the dev/portable start folder,
// XDG_DATA_HOME, shipped resources next to the executable, and the guarded game-file removal under that root.
// POSIX branch only: the Windows branch (wide calls, plat_narrow_path) needs Windows to run (CHANGES-2026-12-12.md).
// No game files, SDL (tests/stubs) or GPU. Run by scripts/test-engine.sh.
#define _GNU_SOURCE
#include "../engine/runtime/paths.c"

#include <limits.h>
#include <sys/wait.h>

#define NAME "Zelda \xc3\x9c \xe6\x97\xa5\xe6\x9c\xac"  // "Zelda Ü 日本" as UTF-8 bytes
static char g_base[PATH_MAX], g_exe[PATH_MAX];
static int failures;

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

// The platform layer pieces paths.c links against.
bool plat_exe_path(char *buf, size_t size) { return (size_t)snprintf(buf, size, "%s", g_exe) < size; }
bool plat_remove_tree(const char *dir) {
    char cmd[PATH_MAX * 2];
    snprintf(cmd, sizeof cmd, "rm -rf -- '%s'", dir);  // (test folders only; the names hold no quote)
    return system(cmd) == 0;
}

static void touch(const char *path) {
    FILE *f = fopen(path, "wb");
    CHECK(f);
    fputs("x", f);
    fclose(f);
}

static bool same_dir(const char *a, const char *b) {
    char ra[PATH_MAX], rb[PATH_MAX];
    return realpath(a, ra) && realpath(b, rb) && !strcmp(ra, rb);
}

// Each case in its own process: rt_paths_init changes the working folder and keeps static state.
static void run(const char *label, void (*body)(void)) {
    fflush(NULL);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        unsetenv("LARECOMP_DATA_ROOT");
        unsetenv("XDG_DATA_HOME");
        CHECK(chdir(g_base) == 0);
        body();
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s %s\n", ok ? "ok  " : "FAIL", label);
    failures += !ok;
}

// The launcher's LARECOMP_DATA_ROOT: a folder that does not exist yet, nested, with spaces and non-ASCII (and a
// trailing slash, as a user may type it).
static void env_root(void) {
    char want[PATH_MAX];
    snprintf(want, sizeof want, "%s/" NAME "/Saves and seeds/", g_base);
    setenv("LARECOMP_DATA_ROOT", want, 1);
    rt_paths_init();
    CHECK(is_dir(want));
    CHECK(same_dir(rt_data_root(), want));
    CHECK(rt_data_root()[0] == '/');
    CHECK(strstr(rt_data_root(), "/" NAME "/Saves and seeds"));  // bytes unchanged, no code page conversion
    CHECK(!rt_dev_mode());
    char cwd[PATH_MAX];
    CHECK(getcwd(cwd, sizeof cwd) && same_dir(cwd, want));
    // The runtime then uses relative paths: a save written there lands in the non-ASCII folder.
    touch("wiiking2.sav.test");
    char saved[PATH_MAX];
    snprintf(saved, sizeof saved, "%s/wiiking2.sav.test", want);
    CHECK(exists(saved));
    // The game folder under that root: guarded removal resolves the same non-ASCII path and removes only game files.
    CHECK(mkdir("extracted", 0755) == 0 && mkdir("extracted/romfs", 0755) == 0);
    touch("extracted/romfs/file.bin");
    touch("extracted/.gamebuild");
    char game[PATH_MAX];
    snprintf(game, sizeof game, "%s/extracted", rt_data_root());
    CHECK(rt_game_files_size(game) == 2);
    CHECK(rt_remove_game_files(game));
    CHECK(!exists("extracted"));
    CHECK(exists("wiiking2.sav.test"));  // saves stay
}

// Dev / portable mode: started from a folder that has extracted/; the start folder is the data root.
static void portable_root(void) {
    char start[PATH_MAX];
    snprintf(start, sizeof start, "%s/" NAME " portable", g_base);
    CHECK(mkdir(start, 0755) == 0);
    CHECK(chdir(start) == 0 && mkdir("extracted", 0755) == 0);
    rt_paths_init();
    CHECK(rt_dev_mode());
    CHECK(same_dir(rt_data_root(), start));
    char out[PATH_MAX], want[PATH_MAX];
    touch("tools.txt");  // a dev resource found relative to the non-ASCII start folder
    CHECK(rt_resource(NULL, "tools.txt", out, sizeof out));
    snprintf(want, sizeof want, "%s/tools.txt", start);
    CHECK(!strcmp(out, want));
}

// AppImage / installed: $XDG_DATA_HOME/skyrecomp under a non-ASCII home.
static void xdg_root(void) {
    char xdg[PATH_MAX], want[PATH_MAX];
    snprintf(xdg, sizeof xdg, "%s/" NAME " home/.local/share", g_base);
    setenv("XDG_DATA_HOME", xdg, 1);
    rt_paths_init();
    snprintf(want, sizeof want, "%s/skyrecomp", xdg);
    CHECK(is_dir(want) && same_dir(rt_data_root(), want));
}

// Shipped files (icon.png) next to an executable that lives in a non-ASCII folder.
static void exe_resource(void) {
    char dir[PATH_MAX], icon[PATH_MAX], out[PATH_MAX];
    snprintf(dir, sizeof dir, "%s/" NAME " program", g_base);
    CHECK(mkdir(dir, 0755) == 0);
    snprintf(icon, sizeof icon, "%s/icon.png", dir);
    touch(icon);
    snprintf(g_exe, sizeof g_exe, "%s/skyrecomp", dir);
    setenv("LARECOMP_DATA_ROOT", dir, 1);
    rt_paths_init();
    CHECK(rt_resource("icon.png", NULL, out, sizeof out));
    CHECK(!strcmp(out, icon));
    rt_window_icon(NULL);  // (stub SDL: only that the lookup runs)
}

// A data root that cannot be created ends start-up with the message naming the non-ASCII folder, exit status 1.
static void unwritable_root(void) {
    char blocker[PATH_MAX], root[PATH_MAX];
    snprintf(blocker, sizeof blocker, "%s/" NAME " file", g_base);
    touch(blocker);  // a file where a folder is needed: fails even for root
    snprintf(root, sizeof root, "%s/Saves", blocker);
    setenv("LARECOMP_DATA_ROOT", root, 1);
    int pipefd[2];
    CHECK(pipe(pipefd) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        dup2(pipefd[1], 2);
        rt_paths_init();
        _exit(0);  // not reached when it fails as it should
    }
    close(pipefd[1]);
    char text[4096] = {0};
    size_t n = 0;
    ssize_t r;
    while (n < sizeof text - 1 && (r = read(pipefd[0], text + n, sizeof text - 1 - n)) > 0) n += (size_t)r;
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1);
    CHECK(strstr(text, "can't write to its data folder"));
    CHECK(strstr(text, NAME " file/Saves"));
}

int main(int argc, char **argv) {
    char tmpl[PATH_MAX];
    snprintf(tmpl, sizeof tmpl, "%s/sst-paths-" NAME "-XXXXXX", argc > 1 ? argv[1] : "/tmp");
    CHECK(mkdtemp(tmpl));
    CHECK(realpath(tmpl, g_base));
    snprintf(g_exe, sizeof g_exe, "%s/bin/skyrecomp", g_base);
    run("LARECOMP_DATA_ROOT with spaces and non-ASCII", env_root);
    run("portable start folder with non-ASCII", portable_root);
    run("XDG_DATA_HOME with non-ASCII", xdg_root);
    run("resource beside a non-ASCII executable folder", exe_resource);
    run("unwritable non-ASCII data folder message", unwritable_root);
    plat_remove_tree(g_base);
    printf("%s\n", failures ? "paths_nonascii_test: FAILED" : "paths_nonascii_test: all passed");
    return failures != 0;
}
