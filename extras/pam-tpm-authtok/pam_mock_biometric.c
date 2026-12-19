#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <security/pam_ext.h>
#include <security/pam_modules.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_CTRL_FILE "/tmp/sddm-mock-bio.ctrl"
#define DEFAULT_TIMEOUT_S 20
#define POLL_INTERVAL_NS  (50L * 1000L * 1000L)
#define CMD_BUF_SIZE      512

static int64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return -1;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void emit_msg(pam_handle_t *pamh, int style, const char *msg)
{
    (void)pam_prompt(pamh, style, NULL, "%s", msg);
}

static void parse_mock_opts(int argc, const char **argv,
                            const char **ctrl_file_out,
                            int *timeout_sec_out)
{
    *ctrl_file_out = DEFAULT_CTRL_FILE;
    *timeout_sec_out = DEFAULT_TIMEOUT_S;

    for (int i = 0; i < argc; i++) {
        if (argv[i] == NULL) {
            continue;
        }
        if (strncmp(argv[i], "ctrl_file=", 10) == 0 && argv[i][10] != '\0') {
            *ctrl_file_out = argv[i] + 10;
        } else if (strncmp(argv[i], "timeout=", 8) == 0) {
            char *end = NULL;
            long val = strtol(argv[i] + 8, &end, 10);
            if (end != argv[i] + 8 && *end == '\0' && val > 0 && val <= 300) {
                *timeout_sec_out = (int)val;
            }
        }
    }
}

static void sleep_poll(int64_t deadline_ms)
{
    int64_t now = monotonic_ms();
    if (now < 0 || now >= deadline_ms) {
        return;
    }
    int64_t rem_ms = deadline_ms - now;
    struct timespec req;
    if (rem_ms * 1000000LL < POLL_INTERVAL_NS) {
        req.tv_sec = 0;
        req.tv_nsec = (long)(rem_ms * 1000000LL);
    } else {
        req.tv_sec = 0;
        req.tv_nsec = POLL_INTERVAL_NS;
    }
    nanosleep(&req, NULL);
}

PAM_EXTERN int pam_sm_authenticate(pam_handle_t *pamh, int flags,
                                   int argc, const char **argv)
{
    (void)flags;

    const char *ctrl_file = NULL;
    int timeout_sec = DEFAULT_TIMEOUT_S;
    parse_mock_opts(argc, argv, &ctrl_file, &timeout_sec);

    emit_msg(pamh, PAM_TEXT_INFO, "Touch fingerprint sensor");

    int64_t start_ms = monotonic_ms();
    if (start_ms < 0) {
        emit_msg(pamh, PAM_ERROR_MSG, "Verification timed out");
        return PAM_AUTHINFO_UNAVAIL;
    }
    int64_t deadline_ms = start_ms + (int64_t)timeout_sec * 1000;

    for (;;) {
        int fd = open(ctrl_file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            char buf[CMD_BUF_SIZE];
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            close(fd);

            if (n > 0) {
                buf[n] = '\0';
                while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
                    buf[--n] = '\0';
                }
                (void)unlink(ctrl_file);

                if (strncmp(buf, "info:", 5) == 0) {
                    emit_msg(pamh, PAM_TEXT_INFO, buf + 5);
                } else if (strncmp(buf, "error:", 6) == 0) {
                    emit_msg(pamh, PAM_ERROR_MSG, buf + 6);
                } else if (strcmp(buf, "success") == 0) {
                    return PAM_SUCCESS;
                } else if (strcmp(buf, "fail") == 0) {
                    return PAM_AUTH_ERR;
                }
            }
        }

        int64_t now = monotonic_ms();
        if (now < 0 || now >= deadline_ms) {
            emit_msg(pamh, PAM_ERROR_MSG, "Verification timed out");
            return PAM_AUTHINFO_UNAVAIL;
        }
        sleep_poll(deadline_ms);
    }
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
