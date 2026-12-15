/* SPDX-License-Identifier: MIT
 * Authenticated BlueZ RFCOMM data receiver. Only the configured PC is accepted.
 * UI reads the small atomic state file; it owns no sockets or receive threads.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#define JSMN_STATIC
#define JSMN_STRICT
#include <jsmn.h>

#define COMMAND_MAX 512
enum command_action {
    COMMAND_PREVIOUS,
    COMMAND_NEXT,
    COMMAND_PLAY_PAUSE,
    COMMAND_SEEK,
    COMMAND_VOLUME,
    COMMAND_MUSIC_OPEN,
    COMMAND_MUSIC_CLOSE
};
static const char *const command_names[] = {"previous", "next",       "play_pause", "seek",
                                            "volume",   "music_open", "music_close"};
struct command {
    uint64_t id, value;
    enum command_action action;
    char track_id[17];
};

static void command_space(const char *s, size_t n, size_t *p) {
    while (*p < n && (s[*p] == ' ' || s[*p] == '\t' || s[*p] == '\r' || s[*p] == '\n'))
        ++*p;
}
static int command_equal(const char *s, const jsmntok_t *t, const char *word) {
    return t->type == JSMN_STRING && (size_t)(t->end - t->start) == strlen(word) &&
           !memcmp(s + t->start, word, strlen(word));
}
static int command_uint(const char *s, const jsmntok_t *t, uint64_t limit, uint64_t *value) {
    if (t->type != JSMN_PRIMITIVE || t->end <= t->start ||
        (t->end - t->start > 1 && s[t->start] == '0'))
        return 0;
    uint64_t v = 0;
    for (int i = t->start; i < t->end; i++) {
        unsigned digit = (unsigned char)s[i] - '0';
        if (digit > 9 || v > limit / 10 || (v == limit / 10 && digit > limit % 10))
            return 0;
        v = v * 10 + digit;
    }
    *value = v;
    return 1;
}
/* jsmn tokenizes JSON but intentionally tolerates some missing separators.
 * Validate the complete flat-object grammar as well as the token schema; no
 * caller-supplied text is ever forwarded without canonical serialization. */
static int command_parse(const char *s, size_t n, uint64_t now, uint64_t last_id,
                         struct command *out) {
    if (!s || !out || !n || n > COMMAND_MAX)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!s[i] || (unsigned char)s[i] >= 127 ||
            ((unsigned char)s[i] < 32 && s[i] != '\t' && s[i] != '\r' && s[i] != '\n'))
            return 0;
    jsmn_parser parser;
    jsmntok_t tokens[10];
    jsmn_init(&parser);
    int count = jsmn_parse(&parser, s, n, tokens, 10);
    if ((count != 5 && count != 7 && count != 9) || tokens[0].type != JSMN_OBJECT ||
        tokens[0].size != (count - 1) / 2)
        return 0;
    struct command result = {0};
    unsigned fields = 0;
    size_t p = 0;
    command_space(s, n, &p);
    if (p >= n || s[p++] != '{')
        return 0;
    for (int i = 1; i < count; i += 2) {
        const jsmntok_t *key = &tokens[i], *value = &tokens[i + 1];
        if (key->type != JSMN_STRING || key->size != 1 || value->size ||
            (value->type != JSMN_STRING && value->type != JSMN_PRIMITIVE))
            return 0;
        command_space(s, n, &p);
        if (key->start <= 0 || p != (size_t)key->start - 1 || s[p] != '"')
            return 0;
        p = (size_t)key->end + 1;
        command_space(s, n, &p);
        if (p >= n || s[p++] != ':')
            return 0;
        command_space(s, n, &p);
        size_t start = (size_t)value->start - (value->type == JSMN_STRING);
        if (p != start)
            return 0;
        p = (size_t)value->end + (value->type == JSMN_STRING);
        unsigned bit;
        if (command_equal(s, key, "id")) {
            bit = 1;
            if (!command_uint(s, value, UINT64_MAX, &result.id))
                return 0;
        } else if (command_equal(s, key, "action")) {
            bit = 2;
            int action;
            for (action = 0; action < 7; action++)
                if (command_equal(s, value, command_names[action]))
                    break;
            if (action == 7)
                return 0;
            result.action = (enum command_action)action;
        } else if (command_equal(s, key, "position_ms")) {
            bit = 4;
            if (!command_uint(s, value, UINT64_C(10000000000), &result.value))
                return 0;
        } else if (command_equal(s, key, "volume_pct")) {
            bit = 8;
            if (!command_uint(s, value, 100, &result.value))
                return 0;
        } else if (command_equal(s, key, "track_id")) {
            bit = 16;
            if (value->type != JSMN_STRING || value->end - value->start != 16)
                return 0;
            for (int j = 0; j < 16; j++) {
                char c = s[value->start + j];
                if (c >= 'A' && c <= 'F')
                    c = (char)(c - 'A' + 'a');
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
                    return 0;
                result.track_id[j] = c;
            }
        } else
            return 0;
        if (fields & bit)
            return 0;
        fields |= bit;
        command_space(s, n, &p);
        if (p >= n || s[p++] != (i + 2 < count ? ',' : '}'))
            return 0;
    }
    command_space(s, n, &p);
    unsigned required = 3 | (result.action == COMMAND_SEEK     ? (4 | (fields & 16))
                             : result.action == COMMAND_VOLUME ? 8
                                                               : 0);
    if (p != n || fields != required || !result.id || result.id <= last_id || result.id > now ||
        now - result.id > 5000)
        return 0;
    *out = result;
    return 1;
}
static size_t command_encode(char *s, size_t capacity, const struct command *c) {
    int n;
    if (c->action == COMMAND_SEEK && c->track_id[0])
        n = snprintf(s, capacity,
                     "{\"id\":%llu,\"action\":\"seek\",\"position_ms\":%llu,\"track_id\":\"%s\"}\n",
                     (unsigned long long)c->id, (unsigned long long)c->value, c->track_id);
    else if (c->action == COMMAND_SEEK || c->action == COMMAND_VOLUME)
        n = snprintf(s, capacity, "{\"id\":%llu,\"action\":\"%s\",\"%s\":%llu}\n",
                     (unsigned long long)c->id, command_names[c->action],
                     c->action == COMMAND_SEEK ? "position_ms" : "volume_pct",
                     (unsigned long long)c->value);
    else
        n = snprintf(s, capacity, "{\"id\":%llu,\"action\":\"%s\"}\n", (unsigned long long)c->id,
                     command_names[c->action]);
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0;
}

#ifndef HWORB_COMMAND_TEST
#include <dbus/dbus.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <bluetooth/bluetooth.h>

#include <ctype.h>
static char bluez_sender[256];
static const char *service_id;
#define ROOT "/run/hw-orb-link"
static DBusConnection *bus;
static int client = -1, security_level;
static volatile sig_atomic_t alive = 1;
static char device_peer[32];
static uint64_t packets, connected_ms;
static unsigned char line[16384];
static size_t used;
static uint64_t mono(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void link_log(const char *message) { fputs(message, stderr); }
static void stop(int s) {
    (void)s;
    alive = 0;
}
static void disconnect_client(void) {
    if (client >= 0)
        close(client);
    unlink(ROOT "/state.json");
    unlink(ROOT "/command.json");
    memset(line, 0, sizeof(line));
    client = -1;
    used = 0;
}
static int allowed(const char *path) {
    const char *p = path ? strstr(path, "/dev_") : NULL;
    return p && !strcmp(p + 5, device_peer);
}
static void reply(DBusMessage *msg, const char *error) {
    DBusMessage *r = error ? dbus_message_new_error(msg, "org.bluez.Error.Rejected", error)
                           : dbus_message_new_method_return(msg);
    if (r) {
        dbus_connection_send(bus, r, NULL);
        dbus_message_unref(r);
    }
}
static DBusHandlerResult dispatch(DBusConnection *connection, DBusMessage *msg, void *unused) {
    (void)connection;
    (void)unused;
    const char *iface = dbus_message_get_interface(msg), *method = dbus_message_get_member(msg);
    if (!iface || !method || !dbus_message_has_sender(msg, bluez_sender))
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    if (!strcmp(iface, "org.bluez.Profile1")) {
        if (!strcmp(method, "NewConnection")) {
            DBusMessageIter it;
            const char *path = NULL;
            int fd = -1;
            if (dbus_message_iter_init(msg, &it) &&
                dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
                dbus_message_iter_get_basic(&it, &path);
                dbus_message_iter_next(&it);
                if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UNIX_FD)
                    dbus_message_iter_get_basic(&it, &fd);
            }
            if (!allowed(path) || fd < 0) {
                if (fd >= 0)
                    close(fd);
                reply(msg, "Unknown peer");
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            disconnect_client();
            client = fcntl(fd, F_DUPFD_CLOEXEC, 3);
            close(fd);
            if (client < 0) {
                reply(msg, "Cannot duplicate transport");
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            struct bt_security security = {0};
            socklen_t security_size = sizeof(security);
            if (getsockopt(client, SOL_BLUETOOTH, BT_SECURITY, &security, &security_size) ||
                security.level < BT_SECURITY_HIGH) {
                disconnect_client();
                reply(msg, "Authenticated encryption required");
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            security_level = security.level;
            fcntl(client, F_SETFL, O_NONBLOCK);
            connected_ms = mono();
            reply(msg, NULL);
            link_log("RFCOMM connected\n");
        } else if (!strcmp(method, "RequestDisconnection")) {
            disconnect_client();
            reply(msg, NULL);
        } else if (!strcmp(method, "Release")) {
            reply(msg, NULL);
            alive = 0;
        } else
            reply(msg, "Unsupported method");
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}
static void option(DBusMessageIter *dict, const char *name, int type, const void *value,
                   const char *sig) {
    DBusMessageIter entry, variant;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &name);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, sig, &variant);
    dbus_message_iter_append_basic(&variant, type, value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}
static int call(DBusMessage *msg) {
    DBusError e;
    dbus_error_init(&e);
    DBusMessage *r = dbus_connection_send_with_reply_and_block(bus, msg, 10000, &e);
    dbus_message_unref(msg);
    if (!r) {
        link_log("BlueZ service registration failed\n");
        dbus_error_free(&e);
        return -1;
    }
    dbus_message_unref(r);
    return 0;
}
static int register_profile(void) {
    const char *path = "/hw/orb/profile", *uuid = service_id, *name = "HW ORB PC Link",
               *role = "server";
    dbus_uint16_t channel = 7;
    dbus_bool_t yes = TRUE;
    DBusMessage *m = dbus_message_new_method_call("org.bluez", "/org/bluez",
                                                  "org.bluez.ProfileManager1", "RegisterProfile");
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &path);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &uuid);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    option(&dict, "Name", DBUS_TYPE_STRING, &name, "s");
    option(&dict, "Role", DBUS_TYPE_STRING, &role, "s");
    option(&dict, "Channel", DBUS_TYPE_UINT16, &channel, "q");
    option(&dict, "RequireAuthentication", DBUS_TYPE_BOOLEAN, &yes, "b");
    option(&dict, "RequireAuthorization", DBUS_TYPE_BOOLEAN, &yes, "b");
    dbus_message_iter_close_container(&it, &dict);
    return call(m);
}
/* Accept Profile1 method calls only from this BlueZ instance. Restart the
 * receiver after a BlueZ restart, so registration and sender are refreshed. */
static int bluez_owner(void) {
    DBusMessage *query = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                      DBUS_INTERFACE_DBUS, "GetNameOwner");
    const char *name = "org.bluez", *owner = NULL;
    if (!query)
        return 0;
    dbus_message_append_args(query, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(bus, query, 5000, NULL);
    dbus_message_unref(query);
    if (!reply)
        return 0;
    int ok = dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &owner, DBUS_TYPE_INVALID) &&
             owner && strlen(owner) < sizeof(bluez_sender);
    if (ok)
        strcpy(bluez_sender, owner);
    dbus_message_unref(reply);
    return ok;
}
static int packet_valid(const unsigned char *s, size_t n) {
    if (n < 8 || s[0] != '{' || s[n - 1] != '}')
        return 0;
    int depth = 0, string = 0, escape = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned c = s[i];
        if (c < 32)
            return 0;
        if (string) {
            if (escape) {
                escape = 0;
                continue;
            }
            if (c == '\\')
                escape = 1;
            else if (c == '"')
                string = 0;
        } else if (c == '"')
            string = 1;
        else if (c == '{' || c == '[') {
            if (++depth > 16)
                return 0;
        } else if (c == '}' || c == ']') {
            if (--depth < 0)
                return 0;
        }
    }
    return !depth && !string && !escape;
}
static void save_packet(void) {
    if (!packet_valid(line, used))
        return;
    int fd =
        open(ROOT "/state.json.new", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return;
    char prefix[200];
    int n = snprintf(prefix, sizeof(prefix),
                     "{\"received_monotonic_ms\":%llu,\"connected_monotonic_ms\":%llu,"
                     "\"transport\":\"Bluetooth RFCOMM\",\"security_level\":%d,\"packet\":",
                     (unsigned long long)mono(), (unsigned long long)connected_ms, security_level);
    int ok = write(fd, prefix, n) == n && write(fd, line, used) == (ssize_t)used &&
             write(fd, "}\n", 2) == 2;
    close(fd);
    if (ok) {
        rename(ROOT "/state.json.new", ROOT "/state.json");
        packets++;
    } else
        unlink(ROOT "/state.json.new");
}
static void read_client(void) {
    unsigned char b[2048];
    ssize_t n;
    while (client >= 0 && (n = read(client, b, sizeof(b))) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            if (b[i] == '\n') {
                save_packet();
                used = 0;
            } else if (used < sizeof(line) - 1)
                line[used++] = b[i];
            else {
                link_log("Oversized packet rejected\n");
                disconnect_client();
                return;
            }
        }
    }
    if (client >= 0 && (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK))) {
        link_log("RFCOMM disconnected\n");
        disconnect_client();
    }
}
static void commands(void) {
    static uint64_t last_id;
    if (client < 0)
        return;
    char b[COMMAND_MAX + 1];
    int fd = open(ROOT "/command.json", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > COMMAND_MAX) {
        close(fd);
        return;
    }
    size_t length = 0;
    while (length < sizeof(b)) {
        ssize_t n = read(fd, b + length, sizeof(b) - length);
        if (n > 0)
            length += (size_t)n;
        else if (n < 0 && errno == EINTR)
            continue;
        else if (n == 0)
            break;
        else {
            close(fd);
            return;
        }
    }
    close(fd);
    struct command c;
    if (!command_parse(b, length, mono(), last_id, &c))
        return;
    char sendbuf[128];
    size_t length_out = command_encode(sendbuf, sizeof(sendbuf), &c);
    if (!length_out)
        return;
    ssize_t done = send(client, sendbuf, length_out, MSG_NOSIGNAL);
    if (done == (ssize_t)length_out)
        last_id = c.id;
    else if (done > 0 || (done < 0 && errno != EAGAIN && errno != EWOULDBLOCK))
        disconnect_client();
}
static int read_config(void) {
    const char *peer = getenv("HWORB_PEER_ADDRESS");
    service_id = getenv("HWORB_SERVICE_UUID");
    if (!peer || strlen(peer) != 17 || !service_id || strlen(service_id) != 36)
        return 0;
    int used_uuid = 0, used_peer = 0;
    for (int i = 0; i < 36; i++) {
        unsigned char c = service_id[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-')
                return 0;
        } else if (!isxdigit(c))
            return 0;
        else if (c != '0')
            used_uuid = 1;
    }
    for (int i = 0; i < 17; i++) {
        unsigned char c = peer[i];
        if (i % 3 == 2) {
            if (c != ':')
                return 0;
            device_peer[i] = '_';
        } else {
            if (!isxdigit(c))
                return 0;
            device_peer[i] = (char)toupper(c);
            if (c != '0')
                used_peer = 1;
        }
    }
    return used_uuid && used_peer;
}
int main(void) {
    if (!read_config()) {
        link_log("Set HWORB_PEER_ADDRESS and HWORB_SERVICE_UUID\n");
        return 2;
    }
    umask(0077);
    struct stat st;
    if ((mkdir(ROOT, 0700) < 0 && errno != EEXIST) || lstat(ROOT, &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 0077))
        return 1;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    DBusError e;
    dbus_error_init(&e);
    bus = dbus_bus_get(DBUS_BUS_SYSTEM, &e);
    if (!bus) {
        dbus_error_free(&e);
        link_log("System bus unavailable\n");
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    DBusObjectPathVTable vt = {.message_function = dispatch};
    if (!bluez_owner() ||
        !dbus_connection_register_object_path(bus, "/hw/orb/profile", &vt, NULL) ||
        register_profile())
        return 1;
    link_log("Authenticated RFCOMM service ready\n");
    while (alive && dbus_connection_get_is_connected(bus)) {
        dbus_connection_read_write_dispatch(bus, 30);
        if (client >= 0)
            read_client();
        commands();
    }
    disconnect_client();
    dbus_connection_unref(bus);
    return 0;
}
#endif /* HWORB_COMMAND_TEST */
