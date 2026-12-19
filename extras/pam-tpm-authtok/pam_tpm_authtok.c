#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <security/pam_ext.h>
#include <security/pam_modules.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_CRED_DIR      "/etc/security/kwallet-tpm"
#define DEFAULT_SYSTEMD_CREDS "/usr/bin/systemd-creds"
#define DEFAULT_KEY_MODE      "host+tpm2"
#define SECRET_BUF_SIZE       1024
#define MAX_SECRET_LEN        (SECRET_BUF_SIZE - 1)
#define CREDS_TIMEOUT_MS      5000
#define MAX_CRED_PATH_LEN     4096

struct module_opts {
    const char *cred_dir;
    const char *systemd_creds;
    const char *key_mode;
    bool allow_test_owner;
};

static bool is_valid_key_mode(const char *mode)
{
    static const char *const allowed[] = {
        "host",
        "tpm2",
        "host+tpm2",
        "auto",
        "auto-initrd",
        NULL
    };
    if (mode == NULL || mode[0] == '\0') {
        return false;
    }
    for (size_t i = 0; allowed[i] != NULL; i++) {
        if (strcmp(mode, allowed[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool parse_opts(pam_handle_t *pamh, int argc, const char **argv,
                       struct module_opts *opts)
{
    opts->cred_dir = DEFAULT_CRED_DIR;
    opts->systemd_creds = DEFAULT_SYSTEMD_CREDS;
    opts->key_mode = DEFAULT_KEY_MODE;
    opts->allow_test_owner = false;

    for (int i = 0; i < argc; i++) {
        const char *arg = argv[i];
        if (arg == NULL) {
            continue;
        }
        if (strncmp(arg, "cred_dir=", 9) == 0) {
            const char *val = arg + 9;
            if (val[0] != '/') {
                pam_syslog(pamh, LOG_ERR, "invalid cred_dir (must be absolute)");
                return false;
            }
            opts->cred_dir = val;
        } else if (strncmp(arg, "systemd_creds=", 14) == 0) {
            const char *val = arg + 14;
            if (val[0] != '/') {
                pam_syslog(pamh, LOG_ERR, "invalid systemd_creds path (must be absolute)");
                return false;
            }
            opts->systemd_creds = val;
        } else if (strncmp(arg, "key_mode=", 9) == 0) {
            const char *val = arg + 9;
            if (!is_valid_key_mode(val)) {
                pam_syslog(pamh, LOG_ERR, "invalid key_mode: %s", val);
                return false;
            }
            opts->key_mode = val;
        } else if (strcmp(arg, "allow_test_owner") == 0) {
            opts->allow_test_owner = true;
        } else {
            pam_syslog(pamh, LOG_WARNING, "ignoring unknown option: %s", arg);
        }
    }
    return true;
}

/* Strict ^[a-z_][a-z0-9_-]{0,31}$ check to prevent path traversal and injection. */
static bool is_valid_username(const char *user)
{
    if (user == NULL || user[0] == '\0') {
        return false;
    }
    unsigned char first = (unsigned char)user[0];
    if (!((first >= 'a' && first <= 'z') || first == '_')) {
        return false;
    }
    size_t len = 1;
    for (; user[len] != '\0'; len++) {
        if (len >= 32) {
            return false;
        }
        unsigned char c = (unsigned char)user[len];
        if (!((c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') ||
              c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool resolve_user_uid(pam_handle_t *pamh, const char *user,
                             bool allow_test_owner, uid_t *uid_out)
{
    long init_size = sysconf(_SC_GETPW_R_SIZE_MAX);
    size_t buf_size = (init_size > 0 && init_size <= 65536) ? (size_t)init_size : 16384;
    char *buf = NULL;
    struct passwd pwd;
    struct passwd *result = NULL;
    int rc = ERANGE;

    for (int attempt = 0; attempt < 4 && rc == ERANGE; attempt++) {
        char *new_buf = realloc(buf, buf_size);
        if (new_buf == NULL) {
            free(buf);
            pam_syslog(pamh, LOG_ERR, "out of memory resolving user %s", user);
            return false;
        }
        buf = new_buf;
        result = NULL;
        rc = getpwnam_r(user, &pwd, buf, buf_size, &result);
        if (rc == ERANGE) {
            buf_size *= 2;
        }
    }

    if (rc != 0 || result == NULL) {
        free(buf);
        pam_syslog(pamh, LOG_ERR, "failed to resolve user %s (rc=%d)", user, rc);
        return false;
    }

    uid_t uid = result->pw_uid;
    free(buf);

    if (!allow_test_owner && uid < 1000) {
        pam_syslog(pamh, LOG_INFO, "skipping system user %s (uid=%lu)",
                   user, (unsigned long)uid);
        return false;
    }

    *uid_out = uid;
    return true;
}

static bool build_cred_path(const struct module_opts *opts, const char *user,
                            char *path_out, size_t path_cap)
{
    size_t dir_len = strlen(opts->cred_dir);
    while (dir_len > 1 && opts->cred_dir[dir_len - 1] == '/') {
        dir_len--;
    }
    int n = snprintf(path_out, path_cap, "%.*s/%s.cred",
                     (int)dir_len, opts->cred_dir, user);
    return (n > 0 && (size_t)n < path_cap);
}

/* Returns: 1 = valid existing file, 0 = ENOENT (missing), -1 = invalid/error */
static int validate_cred_file(pam_handle_t *pamh, const char *cred_path,
                              bool allow_test_owner)
{
    struct stat st;
    if (lstat(cred_path, &st) < 0) {
        if (errno == ENOENT) {
            return 0;
        }
        pam_syslog(pamh, LOG_ERR, "lstat(%s) failed: %m", cred_path);
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        pam_syslog(pamh, LOG_ERR, "credential %s is not a regular file", cred_path);
        return -1;
    }
    if ((st.st_mode & 0077) != 0) {
        pam_syslog(pamh, LOG_ERR,
                   "credential %s has insecure permissions %04o",
                   cred_path, (unsigned)(st.st_mode & 07777));
        return -1;
    }
    if (!allow_test_owner) {
        if (st.st_uid != 0) {
            pam_syslog(pamh, LOG_ERR,
                       "credential %s must be owned by uid 0 (found uid %lu)",
                       cred_path, (unsigned long)st.st_uid);
            return -1;
        }
    } else if (st.st_uid != 0 && st.st_uid != geteuid()) {
        pam_syslog(pamh, LOG_ERR,
                   "credential %s has unexpected owner uid %lu",
                   cred_path, (unsigned long)st.st_uid);
        return -1;
    }
    return 1;
}

static int64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return -1;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int wait_child_with_deadline(pid_t pid, int64_t deadline_ms, int *status_out)
{
    for (;;) {
        pid_t w = waitpid(pid, status_out, WNOHANG);
        if (w == pid) {
            return 0;
        }
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        int64_t now = monotonic_ms();
        if (now < 0 || now >= deadline_ms) {
            return -2; /* timeout */
        }
        struct timespec req = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
        nanosleep(&req, NULL);
    }
}

static void kill_and_reap(pid_t pid)
{
    (void)kill(pid, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
}

static void redirect_fd_to_devnull(int target_fd, int flags)
{
    int fd = open("/dev/null", flags | O_CLOEXEC);
    if (fd < 0) {
        _exit(127);
    }
    if (fd != target_fd) {
        if (dup2(fd, target_fd) < 0) {
            _exit(127);
        }
        close(fd);
    } else {
        int fl = fcntl(target_fd, F_GETFD);
        if (fl >= 0) {
            (void)fcntl(target_fd, F_SETFD, fl & ~FD_CLOEXEC);
        }
    }
}

static void dup_to_std_fd(int src_fd, int target_fd)
{
    if (src_fd != target_fd) {
        if (dup2(src_fd, target_fd) < 0) {
            _exit(127);
        }
        close(src_fd);
    } else {
        int fl = fcntl(target_fd, F_GETFD);
        if (fl >= 0) {
            (void)fcntl(target_fd, F_SETFD, fl & ~FD_CLOEXEC);
        }
    }
}

static void *alloc_locked_secret_buf(pam_handle_t *pamh, size_t *map_len_out,
                                     bool *locked_out)
{
    long ps = sysconf(_SC_PAGESIZE);
    size_t map_len = (ps > 0 && (size_t)ps >= SECRET_BUF_SIZE)
                         ? (size_t)ps
                         : SECRET_BUF_SIZE;

    void *buf = mmap(NULL, map_len, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) {
        pam_syslog(pamh, LOG_ERR, "mmap failed for secret buffer: %m");
        return NULL;
    }

    bool locked = false;
    if (mlock(buf, SECRET_BUF_SIZE) == 0) {
        locked = true;
    } else if (errno == EPERM && geteuid() != 0) {
        locked = false;
    } else {
        pam_syslog(pamh, LOG_ERR, "mlock failed for secret buffer: %m");
        explicit_bzero(buf, SECRET_BUF_SIZE);
        munmap(buf, map_len);
        return NULL;
    }

    *map_len_out = map_len;
    *locked_out = locked;
    return buf;
}

static void free_locked_secret_buf(void *buf, size_t map_len, bool locked)
{
    if (buf == NULL) {
        return;
    }
    explicit_bzero(buf, SECRET_BUF_SIZE);
    if (locked) {
        (void)munlock(buf, SECRET_BUF_SIZE);
    }
    (void)munmap(buf, map_len);
}

static bool decrypt_credential(pam_handle_t *pamh,
                               const struct module_opts *opts,
                               const char *user,
                               uid_t pw_uid,
                               const char *cred_path,
                               char *secret_buf,
                               size_t *secret_len_out)
{
    char uid_arg[64];
    char name_arg[80];
    int un = snprintf(uid_arg, sizeof(uid_arg), "--uid=%lu", (unsigned long)pw_uid);
    int nn = snprintf(name_arg, sizeof(name_arg), "--name=kwallet-%s", user);
    if (un <= 0 || (size_t)un >= sizeof(uid_arg) ||
        nn <= 0 || (size_t)nn >= sizeof(name_arg)) {
        pam_syslog(pamh, LOG_ERR, "failed formatting systemd-creds arguments");
        return false;
    }

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) {
        pam_syslog(pamh, LOG_ERR, "pipe2 failed: %m");
        return false;
    }

    int64_t start_ms = monotonic_ms();
    if (start_ms < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        pam_syslog(pamh, LOG_ERR, "clock_gettime failed: %m");
        return false;
    }
    int64_t deadline_ms = start_ms + CREDS_TIMEOUT_MS;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        pam_syslog(pamh, LOG_ERR, "fork failed: %m");
        return false;
    }

    if (pid == 0) {
        close(pipefd[0]);
        redirect_fd_to_devnull(STDIN_FILENO, O_RDONLY);
        dup_to_std_fd(pipefd[1], STDOUT_FILENO);
        redirect_fd_to_devnull(STDERR_FILENO, O_WRONLY);

        char *const args[] = {
            "systemd-creds",
            "decrypt",
            "--newline=no",
            uid_arg,
            name_arg,
            (char *)cred_path,
            "-",
            NULL
        };
        char *const envp[] = {
            "PATH=/usr/bin:/bin",
            NULL
        };
        execve(opts->systemd_creds, args, envp);
        _exit(127);
    }

    close(pipefd[1]);

    size_t total = 0;
    bool eof = false;
    bool overflow = false;
    bool io_err = false;
    bool timed_out = false;

    while (!eof) {
        int64_t now = monotonic_ms();
        if (now < 0 || now >= deadline_ms) {
            timed_out = true;
            break;
        }
        int remaining = (int)(deadline_ms - now);
        struct pollfd pfd = { .fd = pipefd[0], .events = POLLIN };
        int pr = poll(&pfd, 1, remaining);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            io_err = true;
            break;
        }
        if (pr == 0) {
            timed_out = true;
            break;
        }
        if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            char probe = '\0';
            ssize_t n;
            if (total < MAX_SECRET_LEN) {
                n = read(pipefd[0], secret_buf + total, MAX_SECRET_LEN - total);
            } else {
                /* Read 1 extra byte to detect truncation/overflow instead of clipping. */
                n = read(pipefd[0], &probe, 1);
            }
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                io_err = true;
                break;
            }
            if (n == 0) {
                eof = true;
                break;
            }
            if (total < MAX_SECRET_LEN) {
                total += (size_t)n;
            } else {
                explicit_bzero(&probe, sizeof(probe));
                overflow = true;
                break;
            }
        }
    }

    close(pipefd[0]);

    if (timed_out || io_err || overflow) {
        kill_and_reap(pid);
        if (timed_out) {
            pam_syslog(pamh, LOG_ERR, "systemd-creds decrypt timed out for %s", user);
        } else if (overflow) {
            pam_syslog(pamh, LOG_ERR,
                       "decrypted credential for %s exceeds %d bytes",
                       user, MAX_SECRET_LEN);
        } else {
            pam_syslog(pamh, LOG_ERR, "read error during systemd-creds decrypt: %m");
        }
        return false;
    }

    int status = 0;
    int wrc = wait_child_with_deadline(pid, deadline_ms, &status);
    if (wrc == -2) {
        kill_and_reap(pid);
        pam_syslog(pamh, LOG_ERR, "systemd-creds decrypt exit timed out for %s", user);
        return false;
    }
    if (wrc != 0) {
        pam_syslog(pamh, LOG_ERR, "waitpid failed for systemd-creds decrypt: %m");
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        pam_syslog(pamh, LOG_ERR, "systemd-creds decrypt failed for %s (status=%d)",
                   user, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return false;
    }
    if (total == 0) {
        pam_syslog(pamh, LOG_ERR, "decrypted credential for %s is empty", user);
        return false;
    }
    if (memchr(secret_buf, '\0', total) != NULL) {
        pam_syslog(pamh, LOG_ERR, "decrypted credential for %s contains NUL byte", user);
        return false;
    }

    secret_buf[total] = '\0';
    *secret_len_out = total;
    return true;
}

static bool write_all_with_deadline(int fd, const char *data, size_t len,
                                    int64_t deadline_ms, bool *timed_out_out)
{
    sigset_t block_set, old_set;
    sigemptyset(&block_set);
    sigaddset(&block_set, SIGPIPE);
    bool have_mask = (pthread_sigmask(SIG_BLOCK, &block_set, &old_set) == 0);
    bool had_pending_sigpipe = false;
    if (have_mask) {
        sigset_t pend;
        if (sigpending(&pend) == 0 && sigismember(&pend, SIGPIPE) == 1) {
            had_pending_sigpipe = true;
        }
    }

    bool ok = true;
    bool got_epipe = false;
    size_t off = 0;

    while (off < len) {
        int64_t now = monotonic_ms();
        if (now < 0 || now >= deadline_ms) {
            *timed_out_out = true;
            ok = false;
            break;
        }
        int remaining = (int)(deadline_ms - now);
        struct pollfd pfd = { .fd = fd, .events = POLLOUT };
        int pr = poll(&pfd, 1, remaining);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            ok = false;
            break;
        }
        if (pr == 0) {
            *timed_out_out = true;
            ok = false;
            break;
        }
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EPIPE) {
                got_epipe = true;
            }
            ok = false;
            break;
        }
        off += (size_t)n;
    }

    if (have_mask) {
        if (got_epipe && !had_pending_sigpipe) {
            struct timespec zero = { .tv_sec = 0, .tv_nsec = 0 };
            (void)sigtimedwait(&block_set, NULL, &zero);
        }
        (void)pthread_sigmask(SIG_SETMASK, &old_set, NULL);
    }

    return ok;
}

static bool encrypt_and_replace_credential(pam_handle_t *pamh,
                                           const struct module_opts *opts,
                                           const char *user,
                                           uid_t pw_uid,
                                           const char *cred_path,
                                           const char *secret,
                                           size_t secret_len)
{
    char key_arg[48];
    char uid_arg[64];
    char name_arg[80];
    int kn = snprintf(key_arg, sizeof(key_arg), "--with-key=%s", opts->key_mode);
    int un = snprintf(uid_arg, sizeof(uid_arg), "--uid=%lu", (unsigned long)pw_uid);
    int nn = snprintf(name_arg, sizeof(name_arg), "--name=kwallet-%s", user);
    if (kn <= 0 || (size_t)kn >= sizeof(key_arg) ||
        un <= 0 || (size_t)un >= sizeof(uid_arg) ||
        nn <= 0 || (size_t)nn >= sizeof(name_arg)) {
        pam_syslog(pamh, LOG_ERR, "failed formatting systemd-creds encrypt arguments");
        return false;
    }

    char tmp_path[MAX_CRED_PATH_LEN];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.XXXXXX", cred_path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
        pam_syslog(pamh, LOG_ERR, "temporary credential path too long");
        return false;
    }

    int tmp_fd = mkostemp(tmp_path, O_CLOEXEC);
    if (tmp_fd < 0) {
        pam_syslog(pamh, LOG_ERR, "mkostemp(%s) failed: %m", tmp_path);
        return false;
    }
    if (fchmod(tmp_fd, 0600) < 0) {
        pam_syslog(pamh, LOG_ERR, "fchmod(%s, 0600) failed: %m", tmp_path);
        close(tmp_fd);
        (void)unlink(tmp_path);
        return false;
    }

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) {
        pam_syslog(pamh, LOG_ERR, "pipe2 failed: %m");
        close(tmp_fd);
        (void)unlink(tmp_path);
        return false;
    }

    int64_t start_ms = monotonic_ms();
    if (start_ms < 0) {
        pam_syslog(pamh, LOG_ERR, "clock_gettime failed: %m");
        close(pipefd[0]);
        close(pipefd[1]);
        close(tmp_fd);
        (void)unlink(tmp_path);
        return false;
    }
    int64_t deadline_ms = start_ms + CREDS_TIMEOUT_MS;

    pid_t pid = fork();
    if (pid < 0) {
        pam_syslog(pamh, LOG_ERR, "fork failed: %m");
        close(pipefd[0]);
        close(pipefd[1]);
        close(tmp_fd);
        (void)unlink(tmp_path);
        return false;
    }

    if (pid == 0) {
        (void)umask(0077);
        close(pipefd[1]);
        dup_to_std_fd(pipefd[0], STDIN_FILENO);
        dup_to_std_fd(tmp_fd, STDOUT_FILENO);
        redirect_fd_to_devnull(STDERR_FILENO, O_WRONLY);

        char *const args[] = {
            "systemd-creds",
            "encrypt",
            key_arg,
            "--newline=no",
            uid_arg,
            name_arg,
            "-",
            "-",
            NULL
        };
        char *const envp[] = {
            "PATH=/usr/bin:/bin",
            NULL
        };
        execve(opts->systemd_creds, args, envp);
        _exit(127);
    }

    close(pipefd[0]);

    bool timed_out = false;
    bool wrote_ok = write_all_with_deadline(pipefd[1], secret, secret_len,
                                            deadline_ms, &timed_out);
    close(pipefd[1]);

    if (!wrote_ok) {
        kill_and_reap(pid);
        close(tmp_fd);
        (void)unlink(tmp_path);
        pam_syslog(pamh, LOG_ERR, "failed writing secret to systemd-creds encrypt (%s)",
                   timed_out ? "timeout" : "write error");
        return false;
    }

    int status = 0;
    int wrc = wait_child_with_deadline(pid, deadline_ms, &status);
    if (wrc != 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (wrc == -2) {
            kill_and_reap(pid);
        }
        close(tmp_fd);
        (void)unlink(tmp_path);
        pam_syslog(pamh, LOG_ERR,
                   "systemd-creds encrypt failed for %s (wrc=%d status=%d)",
                   user, wrc, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return false;
    }

    struct stat tst;
    if (fstat(tmp_fd, &tst) < 0 || tst.st_size <= 0) {
        close(tmp_fd);
        (void)unlink(tmp_path);
        pam_syslog(pamh, LOG_ERR, "encrypted credential output for %s is empty", user);
        return false;
    }
    if (fsync(tmp_fd) < 0) {
        pam_syslog(pamh, LOG_WARNING, "fsync(%s) failed: %m", tmp_path);
    }
    close(tmp_fd);

    if (rename(tmp_path, cred_path) < 0) {
        pam_syslog(pamh, LOG_ERR, "rename(%s, %s) failed: %m", tmp_path, cred_path);
        (void)unlink(tmp_path);
        return false;
    }

    return true;
}

PAM_EXTERN int pam_sm_authenticate(pam_handle_t *pamh, int flags,
                                   int argc, const char **argv)
{
    (void)flags;

    struct module_opts opts;
    if (!parse_opts(pamh, argc, argv, &opts)) {
        return PAM_IGNORE;
    }

    const char *user = NULL;
    if (pam_get_user(pamh, &user, NULL) != PAM_SUCCESS || user == NULL) {
        pam_syslog(pamh, LOG_ERR, "pam_get_user failed");
        return PAM_IGNORE;
    }
    if (!is_valid_username(user)) {
        pam_syslog(pamh, LOG_ERR, "rejecting invalid username");
        return PAM_IGNORE;
    }

    uid_t pw_uid = 0;
    if (!resolve_user_uid(pamh, user, opts.allow_test_owner, &pw_uid)) {
        return PAM_IGNORE;
    }

    char cred_path[MAX_CRED_PATH_LEN];
    if (!build_cred_path(&opts, user, cred_path, sizeof(cred_path))) {
        pam_syslog(pamh, LOG_ERR, "credential path too long for user %s", user);
        return PAM_IGNORE;
    }

    int vrc = validate_cred_file(pamh, cred_path, opts.allow_test_owner);
    if (vrc <= 0) {
        return PAM_IGNORE;
    }

    size_t map_len = 0;
    bool locked = false;
    char *secret_buf = alloc_locked_secret_buf(pamh, &map_len, &locked);
    if (secret_buf == NULL) {
        return PAM_IGNORE;
    }

    int ret = PAM_IGNORE;
    size_t secret_len = 0;
    if (decrypt_credential(pamh, &opts, user, pw_uid, cred_path,
                           secret_buf, &secret_len) && secret_len > 0) {
        int prc = pam_set_item(pamh, PAM_AUTHTOK, secret_buf);
        if (prc == PAM_SUCCESS) {
            ret = PAM_SUCCESS;
        } else {
            pam_syslog(pamh, LOG_ERR, "pam_set_item(PAM_AUTHTOK) failed: %s",
                       pam_strerror(pamh, prc));
        }
    }

    free_locked_secret_buf(secret_buf, map_len, locked);
    return ret;
}

PAM_EXTERN int pam_sm_setcred(pam_handle_t *pamh, int flags,
                              int argc, const char **argv)
{
    (void)pamh;
    (void)flags;
    (void)argc;
    (void)argv;
    return PAM_SUCCESS;
}

PAM_EXTERN int pam_sm_chauthtok(pam_handle_t *pamh, int flags,
                                int argc, const char **argv)
{
    if ((flags & PAM_UPDATE_AUTHTOK) == 0) {
        return PAM_IGNORE;
    }

    struct module_opts opts;
    if (!parse_opts(pamh, argc, argv, &opts)) {
        return PAM_IGNORE;
    }

    const char *user = NULL;
    if (pam_get_user(pamh, &user, NULL) != PAM_SUCCESS || user == NULL) {
        pam_syslog(pamh, LOG_ERR, "pam_get_user failed in chauthtok");
        return PAM_IGNORE;
    }
    if (!is_valid_username(user)) {
        pam_syslog(pamh, LOG_ERR, "rejecting invalid username in chauthtok");
        return PAM_IGNORE;
    }

    uid_t pw_uid = 0;
    if (!resolve_user_uid(pamh, user, opts.allow_test_owner, &pw_uid)) {
        return PAM_IGNORE;
    }

    char cred_path[MAX_CRED_PATH_LEN];
    if (!build_cred_path(&opts, user, cred_path, sizeof(cred_path))) {
        pam_syslog(pamh, LOG_ERR, "credential path too long for user %s", user);
        return PAM_IGNORE;
    }

    int vrc = validate_cred_file(pamh, cred_path, opts.allow_test_owner);
    if (vrc <= 0) {
        return PAM_IGNORE;
    }

    const void *item = NULL;
    if (pam_get_item(pamh, PAM_AUTHTOK, &item) != PAM_SUCCESS || item == NULL) {
        return PAM_IGNORE;
    }
    const char *authtok = (const char *)item;
    size_t len = strnlen(authtok, SECRET_BUF_SIZE);
    if (len == 0 || len > MAX_SECRET_LEN) {
        pam_syslog(pamh, LOG_WARNING,
                   "cannot re-seal credential for %s (invalid authtok length)", user);
        return PAM_IGNORE;
    }

    if (!encrypt_and_replace_credential(pamh, &opts, user, pw_uid,
                                        cred_path, authtok, len)) {
        return PAM_IGNORE;
    }

    pam_syslog(pamh, LOG_INFO, "re-sealed TPM credential for user %s", user);
    return PAM_SUCCESS;
}
