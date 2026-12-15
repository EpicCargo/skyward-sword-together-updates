// See sst_path.h.
#include "sst_path.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int sst_utf8_to_utf16(const char *utf8, uint16_t *out, size_t cap) {
    const unsigned char *s = (const unsigned char *)utf8;
    size_t n = 0;
    while (*s) {
        uint32_t c = *s++;
        unsigned more = 0;
        uint32_t least = 0;
        if (c >= 0x80) {
            if (c >= 0xC2 && c <= 0xDF) { more = 1; c &= 0x1F; least = 0x80; }
            else if (c >= 0xE0 && c <= 0xEF) { more = 2; c &= 0x0F; least = 0x800; }
            else if (c >= 0xF0 && c <= 0xF4) { more = 3; c &= 0x07; least = 0x10000; }
            else { errno = EILSEQ; return -1; }
        }
        while (more--) {
            if ((*s & 0xC0) != 0x80) { errno = EILSEQ; return -1; } // also stops at the terminator
            c = c << 6 | (*s++ & 0x3F);
        }
        if (c < least || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) { errno = EILSEQ; return -1; }
        size_t units = c >= 0x10000 ? 2 : 1;
        if (n + units >= cap) { errno = ENAMETOOLONG; return -1; }
        if (units == 2) {
            c -= 0x10000;
            out[n++] = (uint16_t)(0xD800 | c >> 10);
            out[n++] = (uint16_t)(0xDC00 | (c & 0x3FF));
        } else out[n++] = (uint16_t)c;
    }
    if (n >= cap) { errno = ENAMETOOLONG; return -1; }
    out[n] = 0;
    return (int)n;
}

int sst_utf16_to_utf8(const uint16_t *utf16, char *out, size_t cap) {
    size_t n = 0;
    while (*utf16) {
        uint32_t c = *utf16++;
        if (c >= 0xD800 && c <= 0xDBFF && *utf16 >= 0xDC00 && *utf16 <= 0xDFFF)
            c = 0x10000 + ((c - 0xD800) << 10) + (*utf16++ - 0xDC00);
        else if (c >= 0xD800 && c <= 0xDFFF) { errno = EILSEQ; return -1; }
        size_t bytes = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (n + bytes >= cap) { errno = ENAMETOOLONG; return -1; }
        if (bytes == 1) out[n++] = (char)c;
        else if (bytes == 2) { out[n++] = (char)(0xC0 | c >> 6); out[n++] = (char)(0x80 | (c & 0x3F)); }
        else if (bytes == 3) {
            out[n++] = (char)(0xE0 | c >> 12); out[n++] = (char)(0x80 | (c >> 6 & 0x3F)); out[n++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[n++] = (char)(0xF0 | c >> 18); out[n++] = (char)(0x80 | (c >> 12 & 0x3F));
            out[n++] = (char)(0x80 | (c >> 6 & 0x3F)); out[n++] = (char)(0x80 | (c & 0x3F));
        }
    }
    if (n >= cap) { errno = ENAMETOOLONG; return -1; }
    out[n] = 0;
    return (int)n;
}

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#include <wchar.h>
#include <windows.h>

#define WIDE_CAP 2048 // UTF-16 units; callers cap paths at 2048 bytes, and this sits on the caller's stack
_Static_assert(sizeof(wchar_t) == sizeof(uint16_t), "Windows wide characters are UTF-16 units");

static bool wide(const char *path, wchar_t *out) {
    if (!path) { errno = EINVAL; return false; }
    if (sst_utf8_to_utf16(path, (uint16_t *)out, WIDE_CAP) >= 0) return true;
    if (errno != EILSEQ) return false;
    // Not UTF-8: system code page text from the engine's narrow getenv/getcwd.
    if (MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, path, -1, out, WIDE_CAP) > 0) return true;
    errno = GetLastError() == ERROR_INSUFFICIENT_BUFFER ? ENAMETOOLONG : EILSEQ;
    return false;
}

FILE *sst_path_fopen(const char *path, const char *mode) {
    wchar_t w[WIDE_CAP], m[16];
    size_t n = 0;
    if (!mode) { errno = EINVAL; return NULL; }
    for (; mode[n] && n < 15; n++) m[n] = (wchar_t)(unsigned char)mode[n];
    if (mode[n]) { errno = EINVAL; return NULL; }
    m[n] = 0;
    return wide(path, w) ? _wfopen(w, m) : NULL;
}
int sst_path_open(const char *path, int flags, int mode) {
    wchar_t w[WIDE_CAP];
    return wide(path, w) ? _wopen(w, flags, mode) : -1;
}
int sst_path_unlink(const char *path) { wchar_t w[WIDE_CAP]; return wide(path, w) ? _wunlink(w) : -1; }
int sst_path_remove(const char *path) { wchar_t w[WIDE_CAP]; return wide(path, w) ? _wremove(w) : -1; }
int sst_path_rename(const char *from, const char *to) {
    wchar_t a[WIDE_CAP], b[WIDE_CAP];
    return wide(from, a) && wide(to, b) ? _wrename(a, b) : -1;
}
bool sst_path_replace(const char *from, const char *to) {
    wchar_t a[WIDE_CAP], b[WIDE_CAP];
    if (!wide(from, a) || !wide(to, b)) return false;
    if (MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DWORD e = GetLastError();
    errno = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? ENOENT : e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION ? EACCES : EIO;
    return false;
}
int sst_path_mkdir(const char *path) { wchar_t w[WIDE_CAP]; return wide(path, w) ? _wmkdir(w) : -1; }
int sst_path_rmdir(const char *path) { wchar_t w[WIDE_CAP]; return wide(path, w) ? _wrmdir(w) : -1; }
int sst_path_stat(const char *path, SstPathStat *out) {
    wchar_t w[WIDE_CAP];
    struct _stat64 st;
    if (!wide(path, w) || _wstat64(w, &st)) return -1;
    *out = (SstPathStat){.size = st.st_size, .mtime = st.st_mtime,
                         .regular = (st.st_mode & _S_IFMT) == _S_IFREG, .directory = (st.st_mode & _S_IFMT) == _S_IFDIR};
    return 0;
}
bool sst_path_exists(const char *path) { wchar_t w[WIDE_CAP]; return wide(path, w) && !_waccess(w, 0); }
void sst_path_sync_dir(const char *dir) { (void)dir; } // no folder sync through the CRT; NTFS journals the rename
bool sst_path_getenv(const char *name, char *out, size_t cap) {
    wchar_t key[128], value[WIDE_CAP];
    if (!name || !out || !cap || sst_utf8_to_utf16(name, (uint16_t *)key, 128) < 0) return false;
    DWORD n = GetEnvironmentVariableW(key, value, WIDE_CAP);
    return n > 0 && n < WIDE_CAP && sst_utf16_to_utf8((const uint16_t *)value, out, cap) > 0;
}

struct SstDir { intptr_t handle; bool pending; struct _wfinddata64_t data; char name[1024]; };
SstDir *sst_dir_open(const char *path) {
    wchar_t w[WIDE_CAP];
    if (!wide(path, w)) return NULL;
    size_t n = wcslen(w);
    if (n + 3 > WIDE_CAP) { errno = ENAMETOOLONG; return NULL; }
    if (n && w[n - 1] != L'/' && w[n - 1] != L'\\') w[n++] = L'\\';
    w[n++] = L'*'; w[n] = 0;
    SstDir *dir = calloc(1, sizeof *dir);
    if (!dir) { errno = ENOMEM; return NULL; }
    dir->handle = _wfindfirst64(w, &dir->data);
    if (dir->handle == -1) { int e = errno; free(dir); errno = e; return NULL; }
    dir->pending = true;
    return dir;
}
const char *sst_dir_read(SstDir *dir) {
    for (;;) {
        if (dir->pending) dir->pending = false;
        else if (_wfindnext64(dir->handle, &dir->data)) return NULL;
        if (sst_utf16_to_utf8((const uint16_t *)dir->data.name, dir->name, sizeof dir->name) >= 0) return dir->name;
    }
}
void sst_dir_close(SstDir *dir) { if (dir) { _findclose(dir->handle); free(dir); } }

#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

FILE *sst_path_fopen(const char *path, const char *mode) { return fopen(path, mode); }
int sst_path_open(const char *path, int flags, int mode) { return open(path, flags, mode); }
int sst_path_unlink(const char *path) { return unlink(path); }
int sst_path_remove(const char *path) { return remove(path); }
int sst_path_rename(const char *from, const char *to) { return rename(from, to); }
bool sst_path_replace(const char *from, const char *to) { return rename(from, to) == 0; }
int sst_path_mkdir(const char *path) { return mkdir(path, 0755); }
int sst_path_rmdir(const char *path) { return rmdir(path); }
int sst_path_stat(const char *path, SstPathStat *out) {
    struct stat st;
    if (stat(path, &st)) return -1;
    *out = (SstPathStat){.size = st.st_size, .mtime = st.st_mtime, .regular = S_ISREG(st.st_mode), .directory = S_ISDIR(st.st_mode)};
    return 0;
}
bool sst_path_exists(const char *path) { return !access(path, F_OK); }
void sst_path_sync_dir(const char *dir) {
    int fd = open(dir, O_RDONLY);
    if (fd >= 0) { fsync(fd); close(fd); }
}
bool sst_path_getenv(const char *name, char *out, size_t cap) {
    const char *value = name ? getenv(name) : NULL;
    if (!value || !*value || !out || strlen(value) >= cap) return false;
    memcpy(out, value, strlen(value) + 1);
    return true;
}

struct SstDir { DIR *d; };
SstDir *sst_dir_open(const char *path) {
    DIR *d = opendir(path);
    if (!d) return NULL;
    SstDir *dir = malloc(sizeof *dir);
    if (!dir) { closedir(d); errno = ENOMEM; return NULL; }
    dir->d = d;
    return dir;
}
const char *sst_dir_read(SstDir *dir) { struct dirent *e = readdir(dir->d); return e ? e->d_name : NULL; }
void sst_dir_close(SstDir *dir) { if (dir) { closedir(dir->d); free(dir); } }
#endif
