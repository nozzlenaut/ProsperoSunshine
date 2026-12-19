// SPDX-License-Identifier: GPL-3.0-only
// Compile the real injection code with fake libScePad entry points. This
// checks event timestamps and counter progression, not the console ABI.
#include "../src/platform/ps4/scepad_inject.c"
#include <assert.h>
#include <stdio.h>

static uint64_t fake_us = 2000000;
static uint64_t last_timestamp;
static unsigned inserts;
int __wrap_clock_gettime(clockid_t clock, struct timespec *ts) {
    assert(clock == CLOCK_MONOTONIC);
    ts->tv_sec = fake_us / 1000000;
    ts->tv_nsec = (fake_us % 1000000) * 1000;
    return 0;
}
int32_t scePadInit(void) { return 0; }
int32_t scePadVirtualDeviceDeleteDevice(int32_t handle) { return handle == 17 ? 0 : -1; }
int32_t scePadVirtualDeviceInsertData(int32_t handle, const void *pad_data) {
    const sce_pad_data *pad = pad_data;
    assert(handle == 17 && pad->connected);
    assert(pad->timestamp > last_timestamp);
    assert(pad->count == (uint8_t)(++inserts));
    last_timestamp = pad->timestamp;
    return 0;
}

int main(void) {
    const float gyro[3] = {0, 0, 0}, accel[3] = {0, 1, 0};
    assert(ps_scepad_init() == 0);
    for (unsigned i = 0; i < 500; ++i) {
        // 200 motion events/s: the controller clock must follow real time.
        assert(ps_scepad_inject(17, 0, 128, 128, 128, 128, 0, 0, gyro, accel) == 0);
        assert(last_timestamp == fake_us);
        fake_us += 5000;
    }
    assert(ps_scepad_inject(17, 0, 128, 128, 128, 128, 0, 0, gyro, accel) == 0);
    assert(ps_scepad_inject(17, 0, 128, 128, 128, 128, 0, 0, gyro, accel) == 0);
    assert(last_timestamp == fake_us + 1);  // same microsecond still counts as new data
    assert(ps_scepad_remove(17) == 0);
    puts("ps4_scepad_timestamp_test: OK");
}
