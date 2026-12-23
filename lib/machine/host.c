/* SPDX-License-Identifier: Apache-2.0 */
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "machine/host.h"

/* The host answers a later boot at once, so the first boot waits this long. */
#define RESTART_SIGNAL_MS 4000

#ifndef RIG_TAG
#error "RIG_TAG must name the suite"
#endif

int machine_parameter(const char *name, char *value, size_t size)
{
    char line[4096], key[64];
    FILE *stream = fopen("/proc/cmdline", "re");
    if (!stream)
        return 0;
    int found = 0;
    if (fgets(line, sizeof(line), stream)) {
        snprintf(key, sizeof(key), RIG_TAG ".%s=", name);
        size_t length = strlen(key);
        for (char *token = strtok(line, " \n"); token; token = strtok(NULL, " \n")) {
            if (strncmp(token, key, length))
                continue;
            snprintf(value, size, "%s", token + length);
            found = 1;
        }
    }
    fclose(stream);
    return found;
}

int machine_host_available(void)
{
    char value[32];
    return !machine_parameter("host", value, sizeof(value)) || strcmp(value, "unavailable");
}

void machine_host_request(const char *action)
{
    printf(RIG_TAG "-host %s\n", action);
    fflush(stdout);
}

int machine_host_restarted(void)
{
    int buttons[16];
    size_t count = machine_power_buttons(buttons, 16);
    if (!count)
        return -1;
    machine_host_request("boot");
    return machine_power_button_wait(buttons, count, RESTART_SIGNAL_MS);
}

int machine_wait(int (*done)(void *context), void *context, unsigned timeout_ms)
{
    int result = 0;
    for (unsigned waited = 0; !(result = done(context)) && waited < timeout_ms; waited += 50)
        usleep(50000);
    return result;
}

size_t machine_power_buttons(int *fds, size_t max)
{
    glob_t found;
    size_t count = 0;
    if (glob("/sys/class/input/event*/device/name", 0, NULL, &found))
        return 0;
    for (size_t i = 0; i < found.gl_pathc && count < max; ++i) {
        char name[64] = "", event_name[32], device[64];
        FILE *stream = fopen(found.gl_pathv[i], "re");
        if (stream) {
            if (!fgets(name, sizeof(name), stream))
                name[0] = '\0';
            fclose(stream);
        }
        name[strcspn(name, "\n")] = '\0';
        const char *event = strstr(found.gl_pathv[i], "event");
        if (strcmp(name, "Power Button") || sscanf(event, "%31[^/]", event_name) != 1)
            continue;
        snprintf(device, sizeof(device), "/dev/input/%s", event_name);
        int fd = open(device, O_RDONLY | O_CLOEXEC);
        if (fd >= 0)
            fds[count++] = fd;
    }
    globfree(&found);
    return count;
}

int machine_power_button_wait(int *fds, size_t count, unsigned timeout_ms)
{
    struct pollfd pollers[16];
    size_t watched = count < 16 ? count : 16;
    for (size_t i = 0; i < watched; ++i)
        pollers[i] = (struct pollfd){.fd = fds[i], .events = POLLIN};
    int pressed = 0;
    for (unsigned waited = 0; !pressed && waited < timeout_ms; waited += 100) {
        if (poll(pollers, watched, 100) <= 0)
            continue;
        for (size_t i = 0; i < watched; ++i) {
            struct input_event event;
            if (!(pollers[i].revents & POLLIN) ||
                read(fds[i], &event, sizeof(event)) != (ssize_t)sizeof(event))
                continue;
            pressed |= event.type == EV_KEY && event.code == KEY_POWER && event.value == 1;
        }
    }
    for (size_t i = 0; i < count; ++i)
        close(fds[i]);
    return pressed;
}
