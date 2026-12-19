#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <security/pam_ext.h>
#include <security/pam_modules.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#define MAX_BUF 1024

static ssize_t read_file_exact(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t total = 0;
    while (total < cap) {
        ssize_t n = read(fd, buf + total, cap - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return -1;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    close(fd);
    return (ssize_t)total;
}

static void write_result(const char *path, const char *text)
{
    if (path == NULL) {
        return;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return;
    }
    size_t len = strlen(text);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, text + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        off += (size_t)n;
    }
    close(fd);
}

static bool ct_equal(const char *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen) {
        return false;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < alen; i++) {
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static void parse_opts(int argc, const char **argv,
                       const char **out_file,
                       const char **expect_file,
                       const char **set_file)
{
    *out_file = NULL;
    *expect_file = NULL;
    *set_file = NULL;

    for (int i = 0; i < argc; i++) {
        if (argv[i] == NULL) {
            continue;
        }
        if (strncmp(argv[i], "out_file=", 9) == 0 && argv[i][9] != '\0') {
            *out_file = argv[i] + 9;
        } else if (strncmp(argv[i], "expect_file=", 12) == 0 && argv[i][12] != '\0') {
            *expect_file = argv[i] + 12;
        } else if (strncmp(argv[i], "set_file=", 9) == 0 && argv[i][9] != '\0') {
            *set_file = argv[i] + 9;
        }
    }
}

PAM_EXTERN int pam_sm_authenticate(pam_handle_t *pamh, int flags,
                                   int argc, const char **argv)
{
    (void)flags;

    const char *out_file = NULL;
    const char *expect_file = NULL;
    const char *set_file = NULL;
    parse_opts(argc, argv, &out_file, &expect_file, &set_file);

    const void *item = NULL;
    int rc = pam_get_item(pamh, PAM_AUTHTOK, &item);
    if (rc != PAM_SUCCESS || item == NULL || ((const char *)item)[0] == '\0') {
        write_result(out_file, "UNSET\n");
        return PAM_SUCCESS;
    }

    const char *authtok = (const char *)item;
    size_t tok_len = strlen(authtok);

    if (expect_file != NULL) {
        char expected[MAX_BUF];
        ssize_t exp_len = read_file_exact(expect_file, expected, sizeof(expected) - 1);
        if (exp_len < 0) {
            write_result(out_file, "EXPECT_READ_ERROR\n");
            explicit_bzero(expected, sizeof(expected));
            return PAM_AUTH_ERR;
        }
        bool match = ct_equal(authtok, tok_len, expected, (size_t)exp_len);
        explicit_bzero(expected, sizeof(expected));
        write_result(out_file, match ? "MATCH\n" : "MISMATCH\n");
        return match ? PAM_SUCCESS : PAM_AUTH_ERR;
    }

    char msg[64];
    snprintf(msg, sizeof(msg), "SET:%zu\n", tok_len);
    write_result(out_file, msg);
    return PAM_SUCCESS;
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
        return PAM_SUCCESS;
    }

    const char *out_file = NULL;
    const char *expect_file = NULL;
    const char *set_file = NULL;
    parse_opts(argc, argv, &out_file, &expect_file, &set_file);

    if (set_file == NULL) {
        return PAM_SUCCESS;
    }

    char buf[MAX_BUF];
    ssize_t n = read_file_exact(set_file, buf, sizeof(buf) - 1);
    if (n <= 0) {
        explicit_bzero(buf, sizeof(buf));
        return PAM_SYSTEM_ERR;
    }
    buf[n] = '\0';
    int rc = pam_set_item(pamh, PAM_AUTHTOK, buf);
    explicit_bzero(buf, sizeof(buf));
    return rc;
}
