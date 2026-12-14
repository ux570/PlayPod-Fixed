// Host-test link stubs. Local-file fixtures never call these SMB functions.
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "smb2/smb2.h"
#include "smb2/libsmb2.h"

struct smb2_context *smb2_init_context(void) {
    const char *delay=getenv("VUI_SMB_CONNECT_DELAY_MS");
    if(delay&&*delay){unsigned long ms=strtoul(delay,0,10);if(ms<10000)usleep((useconds_t)(ms*1000));}
    return getenv("VUI_SMB_FIXTURE") ? (struct smb2_context *)calloc(1, 1) : 0;
}
void smb2_destroy_context(struct smb2_context *ctx) { free(ctx); }
void smb2_set_timeout(struct smb2_context *ctx, int seconds) { (void)ctx; (void)seconds; }
void smb2_set_version(struct smb2_context *ctx, enum smb2_negotiate_version version) { (void)ctx; (void)version; }
void smb2_set_security_mode(struct smb2_context *ctx, uint16_t mode) { (void)ctx; (void)mode; }
void smb2_set_user(struct smb2_context *ctx, const char *user) { (void)ctx; (void)user; }
void smb2_set_password(struct smb2_context *ctx, const char *password) { (void)ctx; (void)password; }
int smb2_connect_share(struct smb2_context *ctx, const char *server, const char *share, const char *user) {
    (void)ctx; (void)server; (void)share; (void)user; return getenv("VUI_SMB_FIXTURE") ? 0 : -1;
}
struct host_smb_dir { const char *path; unsigned index; };
static const char *entries(const char *path, unsigned index, unsigned *type) {
    static const struct { const char *path, *name; unsigned type; } tree[] = {
        {"", "Xzibit", SMB2_TYPE_DIRECTORY}, {"", "Live Sets", SMB2_TYPE_DIRECTORY},
        {"Xzibit", "Albums", SMB2_TYPE_DIRECTORY}, {"Xzibit", "Restless", SMB2_TYPE_DIRECTORY},
        {"Xzibit/Restless", "01 - Test Song.wav", SMB2_TYPE_FILE},
        {"Xzibit/Albums", "02 - Other Song.wav", SMB2_TYPE_FILE},
        {"Live Sets", "Session.wav", SMB2_TYPE_FILE},
    };
    unsigned seen = 0;
    for (unsigned i = 0; i < sizeof(tree) / sizeof(tree[0]); ++i) {
        if (!strcmp(tree[i].path, path) && seen++ == index) { *type = tree[i].type; return tree[i].name; }
    }
    if(getenv("VUI_SMB_STRESS")&&!path[0]&&index>=2&&index<2+404){
        static char generated[40];
        const unsigned number=index-2;
        const unsigned letter=number/16;
        (void)snprintf(generated,sizeof(generated),"%c Folder %03u",'A'+letter,number%16);
        *type=SMB2_TYPE_DIRECTORY;return generated;
    }
    return 0;
}
struct smb2dir *smb2_opendir(struct smb2_context *ctx, const char *path) {
    if (!getenv("VUI_SMB_FIXTURE") || !ctx || !path) return 0;
    struct host_smb_dir *dir = (struct host_smb_dir *)calloc(1, sizeof(*dir));
    if (dir) dir->path = strdup(path);
    return (struct smb2dir *)dir;
}
void smb2_closedir(struct smb2_context *ctx, struct smb2dir *opaque) {
    (void)ctx; struct host_smb_dir *dir = (struct host_smb_dir *)opaque;
    if (dir) { free((void *)dir->path); free(dir); }
}
struct smb2dirent *smb2_readdir(struct smb2_context *ctx, struct smb2dir *opaque) {
    (void)ctx; struct host_smb_dir *dir = (struct host_smb_dir *)opaque;
    static struct smb2dirent result;
    if (!dir) return 0;
    unsigned type = 0; const char *name = entries(dir->path, dir->index++, &type);
    if (!name) return 0;
    memset(&result, 0, sizeof(result)); result.name = name; result.st.smb2_type = type;
    return &result;
}

struct smb2fh *smb2_open(struct smb2_context *ctx, const char *path, int flags) {
    (void)ctx; (void)path; (void)flags; return 0;
}
int smb2_close(struct smb2_context *ctx, struct smb2fh *fh) {
    (void)ctx; (void)fh; return -1;
}
uint32_t smb2_get_max_read_size(struct smb2_context *ctx) { (void)ctx; return 0; }
int smb2_pread(struct smb2_context *ctx, struct smb2fh *fh, uint8_t *buf, uint32_t count, uint64_t offset) {
    (void)ctx; (void)fh; (void)buf; (void)count; (void)offset; return -1;
}
int smb2_fstat(struct smb2_context *ctx, struct smb2fh *fh, struct smb2_stat_64 *st) {
    (void)ctx; (void)fh; (void)st; return -1;
}

int smb2_get_nterror(struct smb2_context *ctx) { (void)ctx; return 0; }
const char *smb2_get_error(struct smb2_context *ctx) { (void)ctx; return ""; }
