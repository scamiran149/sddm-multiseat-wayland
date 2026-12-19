#define _GNU_SOURCE
#include <security/pam_appl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int test_conv(int num_msg, const struct pam_message **msg,
                     struct pam_response **resp, void *appdata_ptr)
{
    (void)appdata_ptr;

    if (num_msg <= 0 || msg == NULL || resp == NULL) {
        return PAM_CONV_ERR;
    }

    struct pam_response *reply = calloc((size_t)num_msg, sizeof(*reply));
    if (reply == NULL) {
        return PAM_BUF_ERR;
    }

    for (int i = 0; i < num_msg; i++) {
        if (msg[i] == NULL) {
            continue;
        }
        const char *text = msg[i]->msg != NULL ? msg[i]->msg : "";
        switch (msg[i]->msg_style) {
        case PAM_TEXT_INFO:
            printf("CONV_INFO:%s\n", text);
            fflush(stdout);
            break;
        case PAM_ERROR_MSG:
            printf("CONV_ERROR:%s\n", text);
            fflush(stdout);
            break;
        case PAM_PROMPT_ECHO_OFF:
        case PAM_PROMPT_ECHO_ON:
            printf("CONV_PROMPT:%s\n", text);
            fflush(stdout);
            reply[i].resp = strdup("");
            if (reply[i].resp == NULL) {
                for (int j = 0; j < i; j++) {
                    free(reply[j].resp);
                }
                free(reply);
                return PAM_BUF_ERR;
            }
            break;
        default:
            break;
        }
    }

    *resp = reply;
    return PAM_SUCCESS;
}

static const char *rc_name(int rc)
{
    switch (rc) {
    case PAM_SUCCESS:
        return "PAM_SUCCESS";
    case PAM_AUTH_ERR:
        return "PAM_AUTH_ERR";
    case PAM_AUTHINFO_UNAVAIL:
        return "PAM_AUTHINFO_UNAVAIL";
    case PAM_IGNORE:
        return "PAM_IGNORE";
    case PAM_SYSTEM_ERR:
        return "PAM_SYSTEM_ERR";
    default:
        return "PAM_OTHER";
    }
}

int main(int argc, char **argv)
{
    int argi = 1;
    int do_chauthtok = 0;

    if (argi < argc && strcmp(argv[argi], "--chauthtok") == 0) {
        do_chauthtok = 1;
        argi++;
    }

    if (argc - argi != 3) {
        fprintf(stderr, "Usage: %s [--chauthtok] <confdir> <service> <user>\n", argv[0]);
        return 2;
    }

    const char *confdir = argv[argi];
    const char *service = argv[argi + 1];
    const char *user = argv[argi + 2];

    struct pam_conv conv = {
        .conv = test_conv,
        .appdata_ptr = NULL
    };

    pam_handle_t *pamh = NULL;
    int rc = pam_start_confdir(service, user, &conv, confdir, &pamh);
    if (rc != PAM_SUCCESS) {
        printf("PAM_RC=%d (%s) [pam_start_confdir]\n", rc, rc_name(rc));
        return rc == 0 ? 1 : rc;
    }

    if (do_chauthtok) {
        rc = pam_chauthtok(pamh, 0);
    } else {
        rc = pam_authenticate(pamh, 0);
    }

    printf("PAM_RC=%d (%s)\n", rc, rc_name(rc));
    fflush(stdout);

    int end_rc = pam_end(pamh, rc);
    if (end_rc != PAM_SUCCESS) {
        fprintf(stderr, "pam_end returned %d\n", end_rc);
    }

    return rc == PAM_SUCCESS ? 0 : rc;
}
