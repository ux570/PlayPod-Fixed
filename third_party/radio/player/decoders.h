#pragma once
#include <stdint.h>
typedef struct vr_dec vr_dec;
struct smb2_context;
int vr_is_audio(const char *path);
vr_dec *vr_open(const char *path, unsigned *rate, unsigned *ch);
/* Network paths use the already-connected libsmb2 context. SMB I/O is called
   by this decoder instance only; it must not share that context with scanner threads. */
void vr_smb_set_context(struct smb2_context *ctx);
long vr_read(vr_dec *d, int16_t *buf, long frames);   /* interleaved s16, *ch channels; 0 = end */
void vr_close(vr_dec *d);
unsigned long long vr_length(vr_dec *d);              /* frames, 0 = unknown */
int vr_seek(vr_dec *d, unsigned long long frame);     /* 0 = ok */
