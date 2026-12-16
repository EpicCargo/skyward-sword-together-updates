// Engine start-up paths (engine/runtime/paths.c, engines 0135 and 0148) with a data folder whose name holds spaces and
// non-ASCII text ("Zelda Ü 日本"): LARECOMP_DATA_ROOT (as the launcher passes it), the dev/portable start folder,
// XDG_DATA_HOME, shipped resources next to the executable, and the guarded game-file removal under that root; data
// folder paths over 1023 bytes are refused (engine 0148), not cut short.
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

// Runs rt_paths_init in a child with stderr captured; true when start-up ended with exit status 1.
static bool start_fails(char *text, size_t size) {
    int pipefd[2];
    CHECK(pipe(pipefd) == 0);
    fflush(NULL);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        dup2(pipefd[1], 2);
        rt_paths_init();
        _exit(0);  // not reached when it fails as it should
    }
    close(pipefd[1]);
    memset(text, 0, size);
    size_t n = 0;
    ssize_t r;
    while (n < size - 1 && (r = read(pipefd[0], text + n, size - 1 - n)) > 0) n += (size_t)r;
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 1;
}

// A data root that cannot be created ends start-up with the message naming the non-ASCII folder, exit status 1.
static void unwritable_root(void) {
    char blocker[PATH_MAX], root[PATH_MAX];
    snprintf(blocker, sizeof blocker, "%s/" NAME " file", g_base);
    touch(blocker);  // a file where a folder is needed: fails even for root
    snprintf(root, sizeof root, "%s/Saves", blocker);
    setenv("LARECOMP_DATA_ROOT", root, 1);
    char text[4096];
    CHECK(start_fails(text, sizeof text));
    CHECK(strstr(text, "can't write to its data folder"));
    CHECK(strstr(text, NAME " file/Saves"));
}

// "<prefix>/Zelda Ü 日本 deep/.../xxx", exactly total bytes; every folder name well under NAME_MAX.
static void long_path(char *out, size_t size, const char *prefix, size_t total) {
    CHECK(total < size && strlen(prefix) + 40 < total);
    size_t n = (size_t)snprintf(out, size, "%s", prefix);
    while (total - n >= 40) n += (size_t)snprintf(out + n, size - n, "/" NAME " deep");
    out[n++] = '/';
    while (n < total) out[n++] = 'x';
    out[n] = 0;
    CHECK(strlen(out) == total);
}

// Over 1023 bytes: start-up refuses with exit status 1 instead of creating and using a shortened folder.
static void expect_too_long(const char *first) {
    char text[4096];
    CHECK(start_fails(text, sizeof text));
    CHECK(strstr(text, "can't write to its data folder"));
    CHECK(strstr(text, "path is too long"));
    CHECK(!exists(first));  // nothing of the long path was made
}

static void long_env_root(void) {
    char first[PATH_MAX], root[PATH_MAX];
    snprintf(first, sizeof first, "%s/" NAME " long env", g_base);
    long_path(root, sizeof root, first, 1500);
    setenv("LARECOMP_DATA_ROOT", root, 1);
    expect_too_long(first);
}

// Exactly 1023 bytes still fits (the limit is not off by one).
static void longest_env_root(void) {
    char root[PATH_MAX];
    long_path(root, sizeof root, g_base, 1023);
    setenv("LARECOMP_DATA_ROOT", root, 1);
    rt_paths_init();
    CHECK(is_dir(root) && same_dir(rt_data_root(), root));
    CHECK(!strcmp(rt_data_root(), root));
}

// XDG_DATA_HOME fits alone, "/skyrecomp" after it does not.
static void long_xdg_root(void) {
    char first[PATH_MAX], xdg[PATH_MAX];
    snprintf(first, sizeof first, "%s/" NAME " long xdg", g_base);
    long_path(xdg, sizeof xdg, first, 1018);
    setenv("XDG_DATA_HOME", xdg, 1);
    expect_too_long(first);
}

// HOME fits alone, "/.local/share/skyrecomp" after it does not.
static void long_home_root(void) {
    char first[PATH_MAX], home[PATH_MAX];
    snprintf(first, sizeof first, "%s/" NAME " long home", g_base);
    long_path(home, sizeof home, first, 1010);
    setenv("HOME", home, 1);
    expect_too_long(first);
}

// Portable start folder deeper than 1023 bytes (made folder by folder): refused with the same message.
static void long_portable_root(void) {
    for (int i = 0; i < 60; i++) CHECK(mkdir(NAME " portable deep", 0755) == 0 && chdir(NAME " portable deep") == 0);
    CHECK(mkdir("extracted", 0755) == 0);
    char text[4096];
    CHECK(start_fails(text, sizeof text));
    CHECK(strstr(text, "can't write to its data folder"));
    CHECK(strstr(text, "path is too long"));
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
    run("LARECOMP_DATA_ROOT over 1023 bytes refused", long_env_root);
    run("LARECOMP_DATA_ROOT of exactly 1023 bytes kept", longest_env_root);
    run("XDG_DATA_HOME/skyrecomp over 1023 bytes refused", long_xdg_root);
    run("HOME/.local/share/skyrecomp over 1023 bytes refused", long_home_root);
    run("portable start folder over 1023 bytes refused", long_portable_root);
    plat_remove_tree(g_base);
    printf("%s\n", failures ? "paths_nonascii_test: FAILED" : "paths_nonascii_test: all passed");
    return failures != 0;
}
