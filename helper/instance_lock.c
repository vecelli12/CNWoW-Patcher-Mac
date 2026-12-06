#include "instance_lock.h"

#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

bool cnwow_query_proc_info(pid_t pid, uint64_t *out_start_us, uid_t *out_euid,
                           char *out_path, size_t out_path_cap) {
    if (pid <= 1) return false;
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid };
    struct kinfo_proc kp;
    size_t sz = sizeof(kp);
    memset(&kp, 0, sizeof(kp));
    if (sysctl(mib, 4, &kp, &sz, NULL, 0) != 0 || sz < sizeof(kp)) return false;
    if (kp.kp_proc.p_pid != pid) return false;
    if (out_start_us) {
        *out_start_us = (uint64_t)kp.kp_proc.p_starttime.tv_sec * 1000000ULL +
                        (uint64_t)kp.kp_proc.p_starttime.tv_usec;
    }
    if (out_euid) {
        *out_euid = kp.kp_eproc.e_ucred.cr_uid;
    }
    if (out_path && out_path_cap > 0) {
        char tmp[PROC_PIDPATHINFO_MAXSIZE];
        int plen = proc_pidpath(pid, tmp, sizeof(tmp));
        if (plen <= 0) return false;
        snprintf(out_path, out_path_cap, "%s", tmp);
    }
    return true;
}

bool cnwow_is_helper_exe_path(const char *path) {
    if (!path || !path[0]) return false;
    const char *base = strrchr(path, '/');
    base = base ? (base + 1) : path;
    return (strcmp(base, "cnwow-helper") == 0 ||
            strcmp(base, "com.cnwow.patcher.helper") == 0);
}

bool cnwow_is_verified_helper_pid(pid_t pid, uint64_t expected_start_us, uid_t required_uid) {
    if (pid <= 1 || pid == getpid() || expected_start_us == 0) return false;
    uint64_t actual_start_us = 0;
    uid_t actual_euid = (uid_t)-1;
    char pathbuf[PROC_PIDPATHINFO_MAXSIZE];
    if (!cnwow_query_proc_info(pid, &actual_start_us, &actual_euid, pathbuf, sizeof(pathbuf))) {
        return false;
    }
    if (actual_euid != required_uid) return false;
    if (actual_start_us != expected_start_us) return false;
    if (!cnwow_is_helper_exe_path(pathbuf)) return false;
    return true;
}

void cnwow_release_instance_lock(int *pfd) {
    if (!pfd || *pfd < 0) return;
    /* Truncate rather than unlink so concurrent starters always contend on the exact same inode */
    (void)ftruncate(*pfd, 0);
    close(*pfd);
    *pfd = -1;
}

int cnwow_acquire_instance_lock(const char *pid_path, uid_t required_uid) {
    if (!pid_path || !pid_path[0]) return -1;

    int fd = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        fd = open(pid_path, O_CREAT | O_RDWR | O_NOFOLLOW | O_NONBLOCK, 0644);
        if (fd < 0) return -1;

        struct stat st_fd;
        if (fstat(fd, &st_fd) != 0 || !S_ISREG(st_fd.st_mode) || st_fd.st_uid != required_uid) {
            close(fd);
            return -1;
        }

        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            if (errno != EWOULDBLOCK) {
                close(fd);
                return -1;
            }
            /* Another live process currently owns the flock; wait briefly for "<pid> <start_us>" */
            pid_t old_pid = 0;
            uint64_t old_start_us = 0;
            bool parsed = false;
            for (int r = 0; r < 10; r++) {
                char buf[96];
                ssize_t n = pread(fd, buf, sizeof(buf) - 1, 0);
                if (n > 0) {
                    buf[n] = '\0';
                    long p = 0;
                    unsigned long long st_us = 0;
                    if (sscanf(buf, "%ld %llu", &p, &st_us) == 2 &&
                        p > 1 && p <= INT_MAX && st_us > 0) {
                        old_pid = (pid_t)p;
                        old_start_us = (uint64_t)st_us;
                        parsed = true;
                        break;
                    }
                }
                usleep(10000);
            }

            if (parsed && cnwow_is_verified_helper_pid(old_pid, old_start_us, required_uid)) {
                kill(old_pid, SIGTERM);
            }

            bool locked = false;
            for (int w = 0; w < 30; w++) {
                if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
                    locked = true;
                    break;
                }
                usleep(25000);
            }
            if (!locked) {
                close(fd);
                return -1;
            }
        }

        struct stat st_path;
        if (stat(pid_path, &st_path) == 0 &&
            st_path.st_dev == st_fd.st_dev && st_path.st_ino == st_fd.st_ino) {
            break;
        }
        close(fd);
        fd = -1;
    }

    if (fd < 0) return -1;

    uint64_t my_start_us = 0;
    (void)cnwow_query_proc_info(getpid(), &my_start_us, NULL, NULL, 0);
    char out[96];
    int len = snprintf(out, sizeof(out), "%d %llu\n", (int)getpid(), (unsigned long long)my_start_us);
    if (ftruncate(fd, 0) == 0 && len > 0) {
        (void)pwrite(fd, out, (size_t)len, 0);
    }
    (void)fchmod(fd, 0644);
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}
