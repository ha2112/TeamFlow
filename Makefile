CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -O2 -g
CPPFLAGS += -D_POSIX_C_SOURCE=200809L -Icommon

# OpenSSL (libcrypto) and SQLite come from pkg-config so paths work on macOS and Linux.
CRYPTO_CFLAGS := $(shell pkg-config --cflags libcrypto)
CRYPTO_LIBS := $(shell pkg-config --libs libcrypto)
SQLITE_CFLAGS := $(shell pkg-config --cflags sqlite3)
SQLITE_LIBS := $(shell pkg-config --libs sqlite3)

COMMON_OBJS := common/cJSON.o
SERVER_OBJS := server/main.o
CLIENT_OBJS := client/main.o

.PHONY: all test clean

all: server/server client/client

server/server: $(SERVER_OBJS) $(COMMON_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(SQLITE_LIBS) $(CRYPTO_LIBS) -lpthread

client/client: $(CLIENT_OBJS) $(COMMON_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ -lpthread

server/%.o: server/%.c common/protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SQLITE_CFLAGS) $(CRYPTO_CFLAGS) -c -o $@ $<

client/%.o: client/%.c common/protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

common/%.o: common/%.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

test: all
	sh tests/test_schema.sh

clean:
	rm -f server/server client/client */*.o
