CC ?= cc
CFLAGS ?= -Os
BUILD := build
MBED := third_party/mbedtls

STD := -std=c11 -D_XOPEN_SOURCE=700
INCLUDES := -Isrc -isystem $(MBED)/include -Ithird_party -DMBEDTLS_CONFIG_FILE='"mbedtls_config.h"'
SECTIONS := -ffunction-sections -fdata-sections
ifeq ($(shell uname -s),Darwin)
STD += -D_DARWIN_C_SOURCE
GC := -Wl,-dead_strip
else
GC := -Wl,--gc-sections -s
endif
WARN := -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wno-sign-conversion

SRC := $(wildcard src/*.c)
HDR := $(wildcard src/*.h)
OBJ := $(SRC:src/%.c=$(BUILD)/obj/%.o)
LIB_OBJ := $(filter-out $(BUILD)/obj/main.o,$(OBJ))

MBED_SRC := $(wildcard $(MBED)/library/*.c)
TLS_SRC := $(wildcard $(addprefix $(MBED)/library/,ssl*.c mps*.c debug.c net_sockets.c))
X509_SRC := $(wildcard $(addprefix $(MBED)/library/,x509*.c pkcs7.c))
CRYPTO_SRC := $(filter-out $(TLS_SRC) $(X509_SRC),$(MBED_SRC))
mbed_obj = $(1:$(MBED)/library/%.c=$(BUILD)/mbedtls/%.o)
LIBS := $(BUILD)/libmbedtls.a $(BUILD)/libmbedx509.a $(BUILD)/libmbedcrypto.a

all: $(BUILD)/sermo_cli

$(BUILD)/sermo_cli: $(OBJ) $(LIBS)
	$(CC) $(LDFLAGS) $(GC) -o $@ $^

$(BUILD)/test_unit: tests/test_unit.c $(LIB_OBJ) $(LIBS) $(HDR)
	$(CC) $(STD) $(CFLAGS) $(INCLUDES) $(WARN) -o $@ tests/test_unit.c $(LIB_OBJ) $(LIBS)

$(BUILD)/obj/%.o: src/%.c $(HDR) third_party/mbedtls_config.h | $(BUILD)/obj
	$(CC) $(STD) $(CFLAGS) $(SECTIONS) $(INCLUDES) -c -o $@ $<

$(BUILD)/mbedtls/%.o: $(MBED)/library/%.c third_party/mbedtls_config.h | $(BUILD)/mbedtls
	$(CC) $(STD) $(CFLAGS) $(SECTIONS) $(INCLUDES) -c -o $@ $<

$(BUILD)/libmbedtls.a: $(call mbed_obj,$(TLS_SRC))
$(BUILD)/libmbedx509.a: $(call mbed_obj,$(X509_SRC))
$(BUILD)/libmbedcrypto.a: $(call mbed_obj,$(CRYPTO_SRC))
$(LIBS):
	$(AR) rcs $@ $^

$(BUILD)/obj $(BUILD)/mbedtls $(BUILD)/lint:
	mkdir -p $@

test: $(BUILD)/sermo_cli $(BUILD)/test_unit
	python3 -B tests/run.py

test-live: $(BUILD)/sermo_cli
	python3 -B tests/live.py

lint: | $(BUILD)/lint
	for f in $(SRC); do \
		$(CC) $(STD) $(CFLAGS) $(INCLUDES) $(WARN) -c -o $(BUILD)/lint/$$(basename $$f .c).o $$f || exit 1; \
	done

clean:
	rm -rf $(BUILD)

.PHONY: all test test-live lint clean
