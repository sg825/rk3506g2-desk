/* SPDX-License-Identifier: MIT */
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
static int wifi_command(const char *command, char *reply, size_t capacity, int timeout) {
    static unsigned sequence;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un local = {.sun_family = AF_UNIX}, remote = {.sun_family = AF_UNIX};
    snprintf(local.sun_path, sizeof(local.sun_path), "/run/hw-orb-wifi/ctrl-%ld-%u", (long)getpid(),
             ++sequence);
    snprintf(remote.sun_path, sizeof(remote.sun_path), "/var/run/wpa_supplicant/wlan0");
    int result = -1;
    if (!bind(fd, (struct sockaddr *)&local, sizeof(local)) &&
        !connect(fd, (struct sockaddr *)&remote, sizeof(remote))) {
        if (send(fd, command, strlen(command), 0) == (ssize_t)strlen(command)) {
            struct pollfd p = {fd, POLLIN, 0};
            if (poll(&p, 1, timeout) > 0) {
                ssize_t n = recv(fd, reply, capacity - 1, 0);
                if (n >= 0) {
                    reply[n] = 0;
                    result = (int)n;
                }
            }
        }
    }
    close(fd);
    unlink(local.sun_path);
    if (result < 0 && capacity)
        reply[0] = 0;
    return result;
}
static int wifi_ipv4(char *out, size_t size) {
    struct ifaddrs *all;
    if (getifaddrs(&all))
        return 0;
    int found = 0;
    for (struct ifaddrs *a = all; a; a = a->ifa_next)
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && !strcmp(a->ifa_name, "wlan0")) {
            struct sockaddr_in *in = (void *)a->ifa_addr;
            if ((ntohl(in->sin_addr.s_addr) >> 16) != 0xa9fe && in->sin_addr.s_addr) {
                if (inet_ntop(AF_INET, &in->sin_addr, out, size)) {
                    found = 1;
                    break;
                }
            }
        }
    freeifaddrs(all);
    return found;
}
