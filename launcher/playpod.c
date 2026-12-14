// SPDX-License-Identifier: AGPL-3.0-or-later
// playpod.elf: everything in one file. Copies Play Pod onto the PS5, then asks
// the ELF loader that started it to start the player and the card.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>
#include "bundle.h"

#define FOLDER "/user/data/playpod/"
#define PLAYER FOLDER "vintendo-musicd.elf"
#define CARD FOLDER "vintendo-shellui-service.elf"
#define CARD_PROCESS "vintendo-native-ui" // the name the card gives its process
#define LOADER_PORT 9021
#define PLAYER_PORT 9132

typedef struct { char unused[45]; char message[3075]; } notification;
int sceKernelSendNotificationRequest(int, notification*, size_t, int);

static void notify(const char* format, ...) {
    notification request;
    memset(&request, 0, sizeof request);
    va_list args;
    va_start(args, format);
    vsnprintf(request.message, sizeof request.message, format, args);
    va_end(args);
    (void)sceKernelSendNotificationRequest(0, &request, sizeof request, 0);
}

static void pause_ms(long ms) {
    struct timespec wait = {ms / 1000, (ms % 1000) * 1000000L};
    (void)nanosleep(&wait, NULL);
}

static int card_running(void) {
    int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0}, found = 0;
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) || !size || size > 16 * 1024 * 1024) return 0;
    size += size / 4; // processes may start in between
    char* data = malloc(size);
    if (!data) return 0;
    if (!sysctl(mib, 4, data, &size, NULL, 0))
        for (size_t at = 0; at + sizeof(struct kinfo_proc) <= size;) {
            const struct kinfo_proc* p = (const struct kinfo_proc*)(data + at);
            if (p->ki_structsize < (int)sizeof *p || (size_t)p->ki_structsize > size - at) break;
            if (!strncmp(p->ki_comm, CARD_PROCESS, strlen(CARD_PROCESS))) found = 1;
            at += (size_t)p->ki_structsize;
        }
    free(data);
    return found;
}

static int dial(int port, int timeout_s) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct timeval timeout = {timeout_s, 0};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons((unsigned short)port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr*)&to, sizeof to)) { close(fd); return -1; }
    return fd;
}

static int player_running(void) {
    const int fd = dial(PLAYER_PORT, 1);
    if (fd >= 0) close(fd);
    return fd >= 0;
}

static int write_all(int fd, const void* data, size_t size) {
    const char* at = data;
    while (size) {
        const ssize_t n = write(fd, at, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        at += n;
        size -= (size_t)n;
    }
    return 1;
}

static int install(const struct bundled_file* file) {
    char path[256], temporary[264];
    snprintf(path, sizeof path, "%s", file->path);
    for (char* p = path + 1; *p; ++p)
        if (*p == '/') {
            *p = 0;
            if (mkdir(path, 0755) && errno != EEXIST) return 0;
            *p = '/';
        }
    snprintf(temporary, sizeof temporary, "%s.new", path);
    (void)unlink(temporary);
    const int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return 0;
    const int ok = write_all(fd, file->data, (size_t)(file->end - file->data));
    if (close(fd) || !ok || rename(temporary, path)) { (void)unlink(temporary); return 0; }
    return 1;
}

static const struct bundled_file* bundled(const char* path) {
    for (size_t i = 0; i < bundle_count; ++i) if (!strcmp(bundle[i].path, path)) return &bundle[i];
    return NULL;
}

static int plain_start_fds[2], plain_starts;

// Newer loaders start a file by its path; older ones only take the ELF itself.
static int start(const char* path) {
    char text[512];
    int fd = dial(LOADER_PORT, 8);
    if (fd < 0) return 0;
    char encoded[192];
    size_t e = 0;
    for (const char* p = path; *p && e + 4 < sizeof encoded; ++p) {
        if (*p == '/') { memcpy(encoded + e, "%2F", 3); e += 3; }
        else encoded[e++] = *p;
    }
    encoded[e] = 0;
    const int n = snprintf(text, sizeof text,
        "GET /?uri=file%%3A%s%%3Fpipe%%3D0 HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", encoded);
    size_t got = 0;
    if (write_all(fd, text, (size_t)n))
        while (got < sizeof text - 1) {
            const ssize_t r = recv(fd, text + got, sizeof text - 1 - got, 0);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            got += (size_t)r;
        }
    close(fd);
    text[got] = 0;
    if (!strncmp(text, "HTTP/1.", 7)) return !strncmp(text + 8, " 200", 4) && !strstr(text, "Error spawning payload");

    const struct bundled_file* file = bundled(path);
    fd = dial(LOADER_PORT, 8);
    if (fd < 0 || !file) return 0;
    if (!write_all(fd, file->data, (size_t)(file->end - file->data)) || plain_starts == 2) { close(fd); return 0; }
    (void)shutdown(fd, SHUT_WR);
    plain_start_fds[plain_starts++] = fd; // its output; closing it could stop the payload
    return 1;
}

static int wait_for(int (*ready)(void), int seconds) {
    for (int i = 0; i < seconds * 4; ++i) {
        if (ready()) return 1;
        pause_ms(250);
    }
    return 0;
}

int main(void) {
    (void)signal(SIGPIPE, SIG_IGN);
    if (card_running()) {
        notify("Play Pod is already running.\nHold L3 + R3 to open it.");
        return 0;
    }
    for (size_t i = 0; i < bundle_count; ++i)
        if (!install(&bundle[i])) {
            notify("Play Pod couldn't be installed.\nIs the PS5's storage full?");
            return 1;
        }
    if (!player_running() && (!start(PLAYER) || !wait_for(player_running, 20))) {
        notify("Play Pod's player couldn't start.\nRestart your PS5 and try again.");
        return 1;
    }
    pause_ms(1000);
    if (!start(CARD) || !wait_for(card_running, 20)) {
        notify("Play Pod couldn't start.\nRestart your PS5 and try again.");
        return 1;
    }
    // It exits again at once if the PS5 interface can't take it.
    pause_ms(5000);
    if (!card_running()) {
        notify("Play Pod couldn't start.\nRestart your PS5 and try again.");
        return 1;
    }
    notify("Play Pod is ready.\nHold L3 + R3 to open it.");
    if (plain_starts > 0) {
        struct pollfd fds[2];
        int active = plain_starts;
        for (int i = 0; i < plain_starts; ++i) {
            fds[i].fd = plain_start_fds[i];
            fds[i].events = POLLIN;
            fds[i].revents = 0;
        }
        char ignored[512];
        while (active > 0) {
            const int ready = poll(fds, (nfds_t)plain_starts, 1000);
            if (ready < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (!ready) continue;
            for (int i = 0; i < plain_starts; ++i) {
                if (fds[i].fd < 0 || !fds[i].revents) continue;
                if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    close(fds[i].fd);
                    fds[i].fd = -1;
                    --active;
                    continue;
                }
                const ssize_t n = recv(fds[i].fd, ignored, sizeof ignored, MSG_DONTWAIT);
                if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    close(fds[i].fd);
                    fds[i].fd = -1;
                    --active;
                }
            }
        }
        for (int i = 0; i < plain_starts; ++i) {
            if (fds[i].fd >= 0) close(fds[i].fd);
        }
    }
    return 0;
}
