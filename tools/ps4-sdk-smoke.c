// SPDX-License-Identifier: GPL-3.0-only
// Tiny startup test: no Sunshine libraries, capture, or controller injection.
// The SDK still performs its own startup, so this is not a test of bare GoldHEN.
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// The layout matches the SDK's official hello_world sample.
typedef struct {
    char reserved[45];
    char message[3075];
} notify_request_t;

int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

int main(void)
{
    // Write an independent marker before trying the notification. If the
    // notification fails, FTP can still tell us that main() was reached.
    static const char marker[] = "Updated PS4 SDK reached main()\n";
    int fd = open("/data/prospero-sdk-smoke.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        ssize_t written = write(fd, marker, sizeof marker - 1);
        (void)written;
        close(fd);
    }

    notify_request_t request = {0};
    snprintf(request.message, sizeof request.message,
             "Prospero SDK test: main() reached. Marker open %s.",
             fd >= 0 ? "succeeded" : "failed");
    return sceKernelSendNotificationRequest(0, &request, sizeof request, 0);
}
