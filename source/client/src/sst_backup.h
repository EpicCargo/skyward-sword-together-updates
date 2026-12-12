// Save backups: before the mod writes any network progress into a save, the save folder is copied to
// <backup_root>/<YYYYmmdd-HHMMSS>[-NN]/.
//
// Crash safety: files are copied into a hidden staging folder (<backup_root>/.partial-...), flushed to
// disk (fsync/_commit) and only then renamed to the final name, so an interrupted backup never looks
// like a complete one. Stale staging folders are removed by the next backup.
// Consistency: a save file that changes while it is copied fails the backup (the caller retries).
// Retention: the newest `keep` backups are kept, plus the oldest one (the baseline from before the
// first co-op session), so a long run of sessions can never prune the last pre-co-op copy. The backup
// just made is never pruned, even if the clock went backwards. The baseline's name is recorded in
// <backup_root>/.baseline, so a later backup named by a wrong clock cannot take its place.
// keep <= 0 disables pruning.
// Failure (missing source, disk full, name too long, ...) leaves every existing backup untouched.
// A source with no save files (SST's sst-* sidecars do not count) succeeds without a backup: out is
// "", why reads "nothing to back up yet ...", no folder is made and nothing is pruned.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Copies the regular files of save_dir (one level, which is how SkyRecomp stores slots). Writes the
// backup folder's path into out (may be NULL). false + why on failure; the save is never modified.
bool sst_backup_saves(const char *save_dir, const char *backup_root, int keep, char *out, size_t out_size,
                      char *why, size_t why_size);
// Same, and also stores `extra` as <backup>/<extra_name> inside the same atomic backup (e.g. a capture
// of unsaved in-memory progress). extra_name must be a plain file name that is not also a save file.
bool sst_backup_saves_extra(const char *save_dir, const char *backup_root, int keep,
                            const char *extra_name, const void *extra, size_t extra_size,
                            char *out, size_t out_size, char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
