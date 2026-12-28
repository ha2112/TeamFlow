CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -O2 -g
CPPFLAGS += -D_POSIX_C_SOURCE=200809L -Icommon

# OpenSSL (libssl + libcrypto) and SQLite come from pkg-config so paths work on macOS and Linux.
SSL_CFLAGS := $(shell pkg-config --cflags libssl libcrypto)
SSL_LIBS := $(shell pkg-config --libs libssl libcrypto)
SQLITE_CFLAGS := $(shell pkg-config --cflags sqlite3)
SQLITE_LIBS := $(shell pkg-config --libs sqlite3)

COMMON_OBJS := common/cJSON.o common/frame.o common/util.o common/tls.o
SERVER_OBJS := server/main.o server/net.o server/conn.o server/pool.o server/log.o server/dispatch.o \
               server/db.o server/session.o server/password.o server/request.o server/sfu.o \
               server/h_auth.o server/h_project.o server/h_task.o server/h_chat.o server/h_comment.o server/h_dm.o server/h_file.o server/h_call.o
CLIENT_OBJS := client/main.o client/conn.o client/render.o client/cli.o client/gantt.o client/transfer.o

.PHONY: all web test clean

all: server/server client/client tools/rawclient

web:
	npm --prefix web ci || npm --prefix web install
	npm --prefix web run build

server/server: $(SERVER_OBJS) $(COMMON_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(SQLITE_LIBS) $(SSL_LIBS) -lpthread

client/client: $(CLIENT_OBJS) $(COMMON_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(SSL_LIBS) -lpthread

tools/rawclient: tools/rawclient.o common/frame.o
	$(CC) $(CFLAGS) -o $@ $^

tests/test_frame: tests/test_frame.o common/frame.o
	$(CC) $(CFLAGS) -o $@ $^

server/%.o: server/%.c server/*.h common/protocol.h common/frame.h common/util.h common/tls.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SQLITE_CFLAGS) $(SSL_CFLAGS) -c -o $@ $<

client/%.o: client/%.c $(wildcard client/*.h) common/protocol.h common/frame.h common/util.h common/tls.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SSL_CFLAGS) -c -o $@ $<

common/%.o: common/%.c common/*.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SSL_CFLAGS) -c -o $@ $<

tools/%.o: tools/%.c common/protocol.h common/frame.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

tests/%.o: tests/%.c common/protocol.h common/frame.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

test: all tests/test_frame
	sh tests/test_schema.sh
	./tests/test_frame
	sh tests/test_net.sh
	sh tests/test_m2.sh
	sh tests/test_m3_chat.sh
	sh tests/test_m3_comments.sh
	sh tests/test_m3_dm.sh
	sh tests/test_m3_gantt.sh
	sh tests/test_m3_file.sh
	sh tests/test_m4_calls.sh
	sh tests/test_m4_bridge.sh
	sh tests/test_m4_tls.sh
	sh tests/test_m4_reconnect.sh
	sh tests/test_acl.sh

clean:
	rm -f server/server client/client tools/rawclient tests/test_frame */*.o
