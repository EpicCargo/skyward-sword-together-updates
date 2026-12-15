// File access by UTF-8 path for SST's own files (scene history, outage carry, save backups, the
// network log). On Windows the narrow C and Win32 calls (fopen, _open, _mkdir, opendir, MoveFileExA)
// use the system code page: a folder name outside it (a Cyrillic or Japanese user name on an English
// PC, an emoji) cannot be opened through them. These wrappers convert the path to UTF-16 and call the
// wide functions there; elsewhere they are the plain POSIX calls. Paths are UTF-8. On Windows a path
// that is not valid UTF-8 is taken as system code page text, which is what the engine's narrow
// getenv/getcwd hand out, so folders that worked before keep working.
// Failures set errno; a path that cannot be converted gives EILSEQ or ENAMETOOLONG, never ENOENT.
#ifndef SST_PATH_H
#define SST_PATH_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// Strict converters, same code on every platform. They return the length written without the
// terminating zero, or -1 with errno EILSEQ (overlong forms, encoded or unpaired surrogates, values
// past U+10FFFF, cut-off sequences) or ENAMETOOLONG (cap too small; cap counts the terminator).
int sst_utf8_to_utf16(const char *utf8, uint16_t *out, size_t cap);
int sst_utf16_to_utf8(const uint16_t *utf16, char *out, size_t cap);

typedef struct { int64_t size, mtime; bool regular, directory; } SstPathStat;

FILE *sst_path_fopen(const char *path, const char *mode);
int sst_path_open(const char *path, int flags, int mode);
int sst_path_unlink(const char *path);                    // a file
int sst_path_remove(const char *path);                    // C remove()
int sst_path_rename(const char *from, const char *to);    // C rename(): on Windows never replaces
bool sst_path_replace(const char *from, const char *to);  // atomic replace of a file, written through
int sst_path_mkdir(const char *path);                     // mode 0755
int sst_path_rmdir(const char *path);
int sst_path_stat(const char *path, SstPathStat *out);
bool sst_path_exists(const char *path);
void sst_path_sync_dir(const char *dir);                  // POSIX: fsync the folder; Windows: nothing
// A path from the environment as UTF-8 (Windows reads the wide value; narrow getenv loses characters
// outside the code page). False when unset, empty or too long.
bool sst_path_getenv(const char *name, char *out, size_t cap);

typedef struct SstDir SstDir;
SstDir *sst_dir_open(const char *path);
// Next entry name as UTF-8 ("." and ".." included), NULL at the end. Valid until the next call.
// Windows names that are not valid UTF-16 are skipped.
const char *sst_dir_read(SstDir *dir);
void sst_dir_close(SstDir *dir);
#endif
