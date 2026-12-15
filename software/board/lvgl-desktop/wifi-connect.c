/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <openssl/evp.h>
#include "wifi-control.h"
static volatile sig_atomic_t stopped;
static void stop(int sig) {
    (void)sig;
    stopped = 1;
}
static int cmd(const char *s) {
    char r[256];
    return wifi_command(s, r, sizeof(r), 500) >= 0 && !strncmp(r, "OK", 2);
}
static int set(int id, const char *key, const char *value) {
    char c[320];
    snprintf(c, sizeof(c), "SET_NETWORK %d %s %s", id, key, value);
    return cmd(c);
}
static int input(char *out, size_t size) {
    if (!fgets(out, size, stdin))
        return 0;
    size_t n = strlen(out);
    if (!n || out[n - 1] != '\n')
        return 0;
    out[n - 1] = 0;
    return 1;
}
static int hex_value(char c) {
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--self-test")) {
        /* Exercise key derivation using two generated inputs. No profiles used. */
        unsigned char first[32], second[32], salt[4] = {0};
        char input_bytes[8];
        memset(input_bytes, 'a', sizeof input_bytes);
        int ok = PKCS5_PBKDF2_HMAC_SHA1(input_bytes, 8, salt, sizeof salt, 4096, 32, first);
        salt[0] = 1;
        ok = ok && PKCS5_PBKDF2_HMAC_SHA1(input_bytes, 8, salt, sizeof salt, 4096, 32, second);
        ok = ok && memcmp(first, second, sizeof first) != 0;
        explicit_bzero(first, sizeof first);
        explicit_bzero(second, sizeof second);
        puts(ok ? "WPA_DERIVATION_OK" : "WPA_DERIVATION_FAILED");
        return !ok;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    signal(SIGPIPE, SIG_IGN);
    char ssid[67] = {0}, mode[8] = {0}, password[67] = {0}, reply[8192], command[320], tag[100],
         psk[65] = {0};
    unsigned char raw[32], key[32];
    int length = 0, id = -1, old = -1, previous = -1, success = 0, created = 0;
    const char *error = "SERVICE";
    if (!input(ssid, sizeof(ssid)) || !input(mode, sizeof(mode)) ||
        !input(password, sizeof(password))) {
        puts("JOIN_ERR_INPUT");
        return 1;
    }
    size_t chars = strlen(ssid);
    if (!chars || chars > 64 || chars % 2)
        goto bad_input;
    for (size_t i = 0; i < chars; i += 2) {
        int a = hex_value(ssid[i]), b = hex_value(ssid[i + 1]);
        if (a < 0 || b < 0)
            goto bad_input;
        raw[length++] = a * 16 + b;
    }
    if (strcmp(mode, "0") && strcmp(mode, "1"))
        goto bad_input;
    int lock = open("/run/hw-orb-wifi/connect.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
        puts("JOIN_ERR_BUSY");
        return 1;
    }
    snprintf(tag, sizeof(tag), "\"hworb_%s\"", ssid);
    if (wifi_command("STATUS", reply, sizeof(reply), 500) < 0)
        goto finish;
    char *p = strstr(reply, "\nid=");
    if (p)
        previous = atoi(p + 4);
    if (wifi_command("LIST_NETWORKS", reply, sizeof(reply), 500) < 0)
        goto finish;
    char listing[8192];
    snprintf(listing, sizeof(listing), "%s", reply);
    char *save;
    for (char *line = strtok_r(listing, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (line[0] < '0' || line[0] > '9')
            continue;
        int candidate = atoi(line);
        snprintf(command, sizeof(command), "GET_NETWORK %d id_str", candidate);
        if (wifi_command(command, reply, sizeof(reply), 500) > 0) {
            reply[strcspn(reply, "\r\n")] = 0;
            if (!strcmp(reply, tag))
                old = candidate;
        }
    }
    if (password[0]) {
        size_t n = strlen(password);
        int hex = n == 64;
        for (size_t i = 0; i < n; i++) {
            if ((unsigned char)password[i] < 32 || (unsigned char)password[i] > 126)
                goto bad_password;
            if (hex_value(password[i]) < 0)
                hex = 0;
        }
        if (hex)
            memcpy(psk, password, 65);
        else {
            if (n < 8 || n > 63)
                goto bad_password;
            if (!PKCS5_PBKDF2_HMAC_SHA1(password, (int)n, raw, length, 4096, 32, key))
                goto finish;
            for (int i = 0; i < 32; i++)
                snprintf(psk + i * 2, 3, "%02x", key[i]);
        }
    } else if (!strcmp(mode, "1") && old < 0)
        goto bad_password;
    explicit_bzero(password, sizeof(password));
    explicit_bzero(key, sizeof(key));
    if (!strcmp(mode, "1") && !psk[0])
        id = old;
    else {
        if (wifi_command("ADD_NETWORK", reply, sizeof(reply), 500) < 1 || reply[0] < '0' ||
            reply[0] > '9')
            goto finish;
        id = atoi(reply);
        created = 1;
        if (!set(id, "ssid", ssid) || !set(id, "id_str", tag) || !set(id, "scan_ssid", "1") ||
            !set(id, "priority", "100"))
            goto finish;
        if (!set(id, "key_mgmt", !strcmp(mode, "0") ? "NONE" : "WPA-PSK"))
            goto finish;
        if (psk[0] && !set(id, "psk", psk))
            goto finish;
    }
    explicit_bzero(psk, sizeof(psk));
    snprintf(command, sizeof(command), "SELECT_NETWORK %d", id);
    if (!cmd(command))
        goto finish;
    puts("JOIN_CONNECTING");
    error = "AUTH";
    for (int i = 0; i < 30 && !stopped; i++) {
        if (wifi_command("STATUS", reply, sizeof(reply), 500) > 0 &&
            strstr(reply, "wpa_state=COMPLETED")) {
            p = strstr(reply, "\nid=");
            if (p && atoi(p + 4) == id) {
                success = 1;
                break;
            }
        }
        sleep(1);
    }
    if (!success || stopped)
        goto finish;
    /* The new profile is persisted only after successful authentication. */
    if (created && old >= 0 && old != id) {
        snprintf(command, sizeof(command), "REMOVE_NETWORK %d", old);
        cmd(command);
    }
    cmd("ENABLE_NETWORK all");
    if (!cmd("SAVE_CONFIG")) {
        error = "SAVE";
        success = 0;
        goto finish;
    }
    chmod("/etc/hw-orb-wifi/wpa_supplicant.conf", 0600);
    int config = open("/etc/hw-orb-wifi/wpa_supplicant.conf", O_RDONLY);
    if (config >= 0) {
        fsync(config);
        close(config);
    }
    int directory = open("/etc/hw-orb-wifi", O_RDONLY | O_DIRECTORY);
    if (directory >= 0) {
        fsync(directory);
        close(directory);
    }
    puts("JOIN_SAVED");
    for (int i = 0; i < 25 && !stopped; i++) {
        char ip[48];
        if (wifi_ipv4(ip, sizeof(ip))) {
            printf("JOIN_OK %s\n", ip);
            goto finish;
        }
        sleep(1);
    }
    puts("JOIN_DHCP");
    goto finish;
bad_password:
    error = "PASSWORD";
finish:
    explicit_bzero(password, sizeof(password));
    explicit_bzero(psk, sizeof(psk));
    explicit_bzero(key, sizeof(key));
    if (!success) {
        if (created && id >= 0) {
            snprintf(command, sizeof(command), "REMOVE_NETWORK %d", id);
            cmd(command);
        }
        if (!strcmp(error, "SAVE"))
            cmd("RECONFIGURE");
        cmd("ENABLE_NETWORK all");
        if (previous >= 0) {
            snprintf(command, sizeof(command), "SELECT_NETWORK %d", previous);
            cmd(command);
        } else
            cmd("RECONNECT");
        printf("JOIN_ERR_%s\n", error);
    }
    close(lock);
    return success ? 0 : 1;
bad_input:
    explicit_bzero(password, sizeof(password));
    puts("JOIN_ERR_INPUT");
    return 1;
}
