#ifndef CNWOW_INSTANCE_LOCK_H
#define CNWOW_INSTANCE_LOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Query process start timestamp (us since epoch), effective UID, and executable path. */
bool cnwow_query_proc_info(pid_t pid, uint64_t *out_start_us, uid_t *out_euid,
                           char *out_path, size_t out_path_cap);

/* Return true iff path's basename is strictly "cnwow-helper" or "com.cnwow.patcher.helper". */
bool cnwow_is_helper_exe_path(const char *path);

/* Verify a live PID is a helper process matching required_uid, expected_start_us (>0), and basename. */
bool cnwow_is_verified_helper_pid(pid_t pid, uint64_t expected_start_us, uid_t required_uid);

/*
 * Acquire exclusive kernel flock on pid_path (e.g., /var/run/cnwow-patcher.pid).
 *  - Opens with O_CREAT | O_RDWR | O_NOFOLLOW | O_NONBLOCK; rejects symlinks, FIFOs, wrong owners.
 *  - After crash/SIGKILL, kernel has already released flock, so we acquire immediately WITHOUT
 *    signaling any potentially reused PID.
 *  - Only when a live holder currently owns the flock do we read "<pid> <start_time_us>" and
 *    signal SIGTERM after strict 4-way verification (pid, start_time_us, uid, proc_pidpath).
 * Returns locked fd (>=0) on success, -1 on failure.
 */
int cnwow_acquire_instance_lock(const char *pid_path, uid_t required_uid);

/* Truncate lockfile to 0 bytes and close fd (NEVER unlinks, preserving single-inode flock invariant). */
void cnwow_release_instance_lock(int *pfd);

#ifdef __cplusplus
}
#endif

#endif /* CNWOW_INSTANCE_LOCK_H */
