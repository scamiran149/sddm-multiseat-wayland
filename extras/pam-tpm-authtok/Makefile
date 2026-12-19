CC      ?= gcc
CFLAGS  ?= -std=c11 -Wall -Wextra -Werror -O2
SOFLAGS  = -fPIC -shared
LDLIBS   = -lpam

TARGETS  = pam_tpm_authtok.so pam_mock_biometric.so pam_verify_authtok.so pam_chain_test

.PHONY: all test clean

all: $(TARGETS)

pam_tpm_authtok.so: pam_tpm_authtok.c
	$(CC) $(CFLAGS) $(SOFLAGS) -o $@ $< $(LDLIBS)

pam_mock_biometric.so: pam_mock_biometric.c
	$(CC) $(CFLAGS) $(SOFLAGS) -o $@ $< $(LDLIBS)

pam_verify_authtok.so: pam_verify_authtok.c
	$(CC) $(CFLAGS) $(SOFLAGS) -o $@ $< $(LDLIBS)

pam_chain_test: pam_chain_test.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

test: all
	./test_pam_tpm.sh

clean:
	rm -f $(TARGETS) *.o
