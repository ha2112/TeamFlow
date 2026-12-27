#include "sfu.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "cJSON.h"
#include "frame.h"
#include "log.h"
#include "util.h"

static int sfu_enabled;
static char sfu_host[128];
static int sfu_port = 8088;
static char sfu_base_path[128] = "/janus";

int sfu_init(const char *janus_url)
{
    sfu_enabled = 0;
    if (janus_url == NULL || janus_url[0] == '\0')
        return 0;

    const char *p = janus_url;
    if (strncmp(p, "http://", 7) != 0)
    {
        fprintf(stderr, "SFU URL must start with http://\n");
        return -1;
    }
    p += 7;
    const char *slash = strchr(p, '/');
    const char *host_end = slash ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(host_end - p));
    size_t hlen = colon ? (size_t)(colon - p) : (size_t)(host_end - p);
    if (hlen == 0 || hlen >= sizeof(sfu_host))
    {
        fprintf(stderr, "invalid SFU host\n");
        return -1;
    }
    memcpy(sfu_host, p, hlen);
    sfu_host[hlen] = '\0';

    if (colon)
    {
        sfu_port = atoi(colon + 1);
        if (sfu_port <= 0 || sfu_port > 65535)
        {
            fprintf(stderr, "invalid SFU port\n");
            return -1;
        }
    }
    else
        sfu_port = 8088;

    if (slash)
        snprintf(sfu_base_path, sizeof(sfu_base_path), "%s", slash);
    else
        snprintf(sfu_base_path, sizeof(sfu_base_path), "/janus");
    size_t plen = strlen(sfu_base_path);
    while (plen > 1 && sfu_base_path[plen - 1] == '/')
        sfu_base_path[--plen] = '\0';

    sfu_enabled = 1;
    return 0;
}

int sfu_is_enabled(void)
{
    return sfu_enabled;
}

// Sends a single HTTP/1.1 POST JSON request to the Janus server and parses the JSON response.
static cJSON *janus_post(const char *path, const cJSON *payload)
{
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", sfu_port);
    if (getaddrinfo(sfu_host, port_str, &hints, &res) != 0 || res == NULL)
        return NULL;

    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0)
    {
        freeaddrinfo(res);
        return NULL;
    }
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(fd, res->ai_addr, res->ai_addrlen) < 0)
    {
        close(fd);
        freeaddrinfo(res);
        return NULL;
    }
    freeaddrinfo(res);

    char *body = cJSON_PrintUnformatted(payload);
    if (body == NULL)
    {
        close(fd);
        return NULL;
    }
    size_t blen = strlen(body);
    char header[512];
    int hlen = snprintf(header, sizeof(header),
                        "POST %s HTTP/1.1\r\n"
                        "Host: %s:%d\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n\r\n",
                        path, sfu_host, sfu_port, blen);
    int send_ok = (hlen > 0 && (size_t)hlen < sizeof(header) &&
                   send_all(fd, header, (size_t)hlen) == 0 &&
                   send_all(fd, body, blen) == 0);
    cJSON_free(body);
    if (!send_ok)
    {
        close(fd);
        return NULL;
    }

    char resp[32768];
    size_t total = 0;
    while (total + 1 < sizeof(resp))
    {
        ssize_t n = recv(fd, resp + total, sizeof(resp) - 1 - total, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        total += (size_t)n;
    }
    close(fd);
    resp[total] = '\0';

    // Require HTTP 2xx and parse the JSON body after \r\n\r\n.
    if (strncmp(resp, "HTTP/1.", 7) != 0)
        return NULL;
    const char *sp = strchr(resp, ' ');
    if (sp == NULL || atoi(sp + 1) < 200 || atoi(sp + 1) >= 300)
        return NULL;
    const char *sep = strstr(resp, "\r\n\r\n");
    if (sep == NULL)
        return NULL;
    return cJSON_Parse(sep + 4);
}

static long long janus_session_and_attach(long long *handle_out)
{
    char tx[17];
    if (tf_random_hex(8, tx) < 0)
        return 0;

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "janus", "create");
    cJSON_AddStringToObject(req, "transaction", tx);
    cJSON *res = janus_post(sfu_base_path, req);
    cJSON_Delete(req);
    if (res == NULL)
        return 0;
    const cJSON *jstat = cJSON_GetObjectItemCaseSensitive(res, "janus");
    const cJSON *jdata = cJSON_GetObjectItemCaseSensitive(res, "data");
    const cJSON *jsid = cJSON_GetObjectItemCaseSensitive(jdata, "id");
    long long sid = (cJSON_IsString(jstat) && strcmp(jstat->valuestring, "success") == 0 && cJSON_IsNumber(jsid))
                        ? (long long)jsid->valuedouble
                        : 0;
    cJSON_Delete(res);
    if (sid <= 0)
        return 0;

    char sess_path[256];
    snprintf(sess_path, sizeof(sess_path), "%s/%lld", sfu_base_path, sid);
    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "janus", "attach");
    cJSON_AddStringToObject(req, "plugin", "janus.plugin.videoroom");
    cJSON_AddStringToObject(req, "transaction", tx);
    res = janus_post(sess_path, req);
    cJSON_Delete(req);
    if (res == NULL)
        return 0;
    jstat = cJSON_GetObjectItemCaseSensitive(res, "janus");
    jdata = cJSON_GetObjectItemCaseSensitive(res, "data");
    const cJSON *jhid = cJSON_GetObjectItemCaseSensitive(jdata, "id");
    long long hid = (cJSON_IsString(jstat) && strcmp(jstat->valuestring, "success") == 0 && cJSON_IsNumber(jhid))
                        ? (long long)jhid->valuedouble
                        : 0;
    cJSON_Delete(res);
    if (hid <= 0)
        return 0;
    *handle_out = hid;
    return sid;
}

int sfu_create_room(long long seed, char room_out[64])
{
    if (!sfu_enabled)
    {
        char rand_hex[9];
        if (tf_random_hex(4, rand_hex) < 0)
            snprintf(room_out, 64, "room-%lld", seed);
        else
            snprintf(room_out, 64, "room-%lld-%s", seed, rand_hex);
        return 0;
    }

    long long hid = 0;
    long long sid = janus_session_and_attach(&hid);
    if (sid <= 0)
    {
        log_line("sfu: failed to attach Janus VideoRoom at %s:%d", sfu_host, sfu_port);
        return -1;
    }

    long long room_num = 100000 + (seed % 800000);
    char tx[17];
    tf_random_hex(8, tx);
    char hpath[256];
    snprintf(hpath, sizeof(hpath), "%s/%lld/%lld", sfu_base_path, sid, hid);

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "janus", "message");
    cJSON_AddStringToObject(req, "transaction", tx);
    cJSON *body = cJSON_AddObjectToObject(req, "body");
    cJSON_AddStringToObject(body, "request", "create");
    cJSON_AddNumberToObject(body, "room", (double)room_num);
    cJSON_AddNumberToObject(body, "publishers", 16);

    cJSON *res = janus_post(hpath, req);
    cJSON_Delete(req);
    if (res == NULL)
        return -1;

    const cJSON *jstat = cJSON_GetObjectItemCaseSensitive(res, "janus");
    const cJSON *plug = cJSON_GetObjectItemCaseSensitive(res, "plugindata");
    const cJSON *pdata = cJSON_GetObjectItemCaseSensitive(plug, "data");
    const cJSON *vr = cJSON_GetObjectItemCaseSensitive(pdata, "videoroom");
    int ok = cJSON_IsString(jstat) && strcmp(jstat->valuestring, "success") == 0 &&
             cJSON_IsString(vr) && strcmp(vr->valuestring, "created") == 0;
    const cJSON *jroom = cJSON_GetObjectItemCaseSensitive(pdata, "room");
    if (ok && cJSON_IsNumber(jroom))
        room_num = (long long)jroom->valuedouble;
    cJSON_Delete(res);

    if (!ok)
    {
        log_line("sfu: Janus VideoRoom create failed");
        return -1;
    }
    snprintf(room_out, 64, "%lld", room_num);
    log_line("sfu: created Janus room %s", room_out);
    return 0;
}

void sfu_destroy_room(const char *room_id)
{
    if (!sfu_enabled || room_id == NULL || room_id[0] == '\0')
        return;
    long long room_num = strtoll(room_id, NULL, 10);
    if (room_num <= 0)
        return;
    long long hid = 0;
    long long sid = janus_session_and_attach(&hid);
    if (sid <= 0)
        return;
    char tx[17];
    tf_random_hex(8, tx);
    char hpath[256];
    snprintf(hpath, sizeof(hpath), "%s/%lld/%lld", sfu_base_path, sid, hid);

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "janus", "message");
    cJSON_AddStringToObject(req, "transaction", tx);
    cJSON *body = cJSON_AddObjectToObject(req, "body");
    cJSON_AddStringToObject(body, "request", "destroy");
    cJSON_AddNumberToObject(body, "room", (double)room_num);
    cJSON *res = janus_post(hpath, req);
    cJSON_Delete(req);
    cJSON_Delete(res);
}
