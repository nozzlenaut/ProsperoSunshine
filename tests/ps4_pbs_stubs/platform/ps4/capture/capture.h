// Test doubles for the subset of PBS used by the PS4 session wrapper.
#pragma once
#include <stdio.h>
#include <stddef.h>
int pbs_ps4_capture_begin(FILE *);
int pbs_ps4_capture_reset(FILE *);
int pbs_ps4_capture_cleanup_pending(void);
void pbs_ps4_capture_end(void);
int pbs_ps4_init(void);
int pbs_ps4_term(void);
int pbs_ps4_open(void **, const void *);
int pbs_ps4_start(void *);
int pbs_ps4_stop(void *);
int pbs_ps4_close(void *);
int pbs_ps4_info(void *, unsigned, void *, size_t);
int pbs_ps4_read(void *, void *, size_t, void *, int);
int pbs_ps4_keyframe(void *);
int pbs_ps4_audio_open(void **, const void *, size_t);
int pbs_ps4_audio_read(void *, void *, size_t, void *);
int pbs_ps4_audio_close(void *);

