// VI-Patch radio decoders. Third-party single-file decoders, licence headers kept in their files:
//   dr_mp3 / dr_flac / dr_wav (mackron/dr_libs) - public domain or MIT-0
//   stb_vorbis (nothings/stb)                    - public domain or MIT
#define DR_MP3_IMPLEMENTATION
#include "../third_party/dr_mp3.h"
#define DR_FLAC_IMPLEMENTATION
#include "../third_party/dr_flac.h"
#define DR_WAV_IMPLEMENTATION
#include "../third_party/dr_wav.h"
#include "../third_party/stb_vorbis.c"
#include <stdlib.h>
#include <strings.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <inttypes.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <unistd.h>
#include "smb2/smb2.h"
#include "smb2/libsmb2.h"
#include "decoders.h"

#define VR_RING_BYTES (512 * 1024)
#define VR_SMB_CHUNK (64 * 1024)
#define VR_FILE_LIMIT (128ULL * 1024 * 1024)
struct smb_stream { struct smb2_context *ctx; struct smb2fh *fh; char url[2048]; int http, http_fd; uint64_t http_cursor; uint8_t http_pending[8192]; size_t http_pending_at,http_pending_used; uint8_t *ring; pthread_mutex_t mutex; pthread_cond_t changed; pthread_t worker; uint64_t size, read_at, consumed; size_t used; int eof, failed, stop, worker_started, sync_ready; };
static struct smb2_context *g_smb;
void vr_smb_set_context(struct smb2_context *ctx) { g_smb=ctx; }
static void http_diag(const char *fmt,...) {
    FILE *f=fopen("/data/vi-patch/radio/http-debug.log","a");if(!f)return;
    va_list ap;va_start(ap,fmt);vfprintf(f,fmt,ap);va_end(ap);fputc('\n',f);fclose(f);
}

struct http_target { char host[256]; char path[1536]; char host_header[300]; unsigned short port; };
static int http_target_parse(const char *url, struct http_target *t) {
    if (strncmp(url, "http://", 7)) return -1;
    const char *a=url+7, *slash=strchr(a,'/');
    if (!slash) return -1;
    size_t an=(size_t)(slash-a); if (!an || an>=sizeof t->host_header) return -1;
    memcpy(t->host_header,a,an);t->host_header[an]=0;
    snprintf(t->path,sizeof t->path,"%s",slash);
    char authority[300];memcpy(authority,a,an);authority[an]=0;
    char *colon=strrchr(authority,':');t->port=80;
    if(colon){*colon++=0;char *end=NULL;long p=strtol(colon,&end,10);if(!end||*end||p<1||p>65535)return -1;t->port=(unsigned short)p;}
    if(!authority[0]||strlen(authority)>=sizeof t->host)return -1;
    snprintf(t->host,sizeof t->host,"%s",authority);
    return 0;
}
static int header_value(const char *headers,const char *name,char *out,size_t cap) {
    size_t nn=strlen(name);const char *p=strstr(headers,"\r\n");if(!p)return -1;p+=2;
    /* The caller cuts the block at the blank line, so the LAST header has no trailing CRLF (Python sends
       Content-Length last): treat the end of the string as the end of that line. */
    while(*p){const char *e=strstr(p,"\r\n");if(!e)e=p+strlen(p);if(e==p)break;const char *c=memchr(p,':',(size_t)(e-p));
        if(c&&(size_t)(c-p)==nn&&!strncasecmp(p,name,nn)){const char *v=c+1;while(v<e&&(*v==' '||*v=='\t'))v++;size_t n=(size_t)(e-v);while(n&&(v[n-1]==' '||v[n-1]=='\t'))n--;if(n>=cap)return -1;memcpy(out,v,n);out[n]=0;return 0;}if(!*e)break;p=e+2;
    }return -1;
}
static int http_send_all(int fd,const char *p,size_t n) {
    while(n){ssize_t w=send(fd,p,n,0);if(w<0){if(errno==EINTR)continue;return -1;}if(!w)return -1;p+=w;n-=(size_t)w;}return 0;
}
/* Stream one ordinary HTTP response into the existing bounded ring. The PS5
   network path strips Range/query headers, so keep a single GET connection and
   skip forward only after an explicit decoder seek. */
static int http_connect_at(struct smb_stream *s,uint64_t offset) {
    if(s->http_fd>=0){close(s->http_fd);s->http_fd=-1;}
    struct http_target t;if(http_target_parse(s->url,&t)){http_diag("parse URL failed");return -1;}
    char service[8],request[2300];snprintf(service,sizeof service,"%u",t.port);
    struct addrinfo hints={0},*ai=NULL;hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;
    int ge=getaddrinfo(t.host,service,&hints,&ai);if(ge!=0||!ai){http_diag("DNS %s:%s failed: %s",t.host,service,gai_strerror(ge));return -1;}
    int fd=socket(ai->ai_family,ai->ai_socktype,ai->ai_protocol);if(fd<0){http_diag("socket failed: errno=%d",errno);freeaddrinfo(ai);return -1;}
    struct timeval timeout={.tv_sec=8,.tv_usec=0};setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout);
    if(connect(fd,ai->ai_addr,(socklen_t)ai->ai_addrlen)){int e=errno;http_diag("connect failed: errno=%d",e);close(fd);freeaddrinfo(ai);return -1;}freeaddrinfo(ai);
    int rn=snprintf(request,sizeof request,"GET %s HTTP/1.1\r\nHost: %s\r\nAccept: audio/mpeg, application/octet-stream\r\nConnection: close\r\nUser-Agent: VintendoRadioVI/1\r\n\r\n",t.path,t.host_header);
    if(rn<0||(size_t)rn>=sizeof request||http_send_all(fd,request,(size_t)rn)){http_diag("send request failed: errno=%d",errno);close(fd);return -1;}
    char header[8193];size_t have=0,header_end=0;char *mark=NULL;
    while(have<8192&&!mark){ssize_t n=recv(fd,header+have,8192-have,0);if(n<0){if(errno==EINTR)continue;http_diag("read headers failed: errno=%d",errno);close(fd);return -1;}if(!n){http_diag("connection closed in headers");close(fd);return -1;}have+=(size_t)n;header[have]=0;mark=strstr(header,"\r\n\r\n");}
    if(!mark){http_diag("response headers too large bytes=%zu prefix=%.100s",have,header);close(fd);return -1;}header_end=(size_t)(mark-header)+4;mark[0]=0;
    int status=0;if(sscanf(header,"HTTP/%*s %d",&status)!=1||status!=200){http_diag("HTTP response status=%d line=%.100s",status,header);close(fd);return -1;}
    char value[256];if(header_value(header,"Content-Length",value,sizeof value)){http_diag("missing Content-Length: %.300s",header);close(fd);return -1;}
    unsigned long long total=strtoull(value,NULL,10);if(!total||total>VR_FILE_LIMIT||(s->size&&s->size!=(uint64_t)total)||offset>(uint64_t)total){http_diag("bad content length=%llu expected=%llu offset=%llu",total,(unsigned long long)s->size,(unsigned long long)offset);close(fd);return -1;}
    http_diag("HTTP 200 content-length=%llu offset=%llu",total,(unsigned long long)offset);
    s->size=(uint64_t)total;s->http_fd=fd;s->http_cursor=0;s->http_pending_at=0;s->http_pending_used=have-header_end;
    if(s->http_pending_used)memcpy(s->http_pending,header+header_end,s->http_pending_used);
    while(s->http_cursor<offset){size_t from_pending=s->http_pending_used-s->http_pending_at;if(from_pending){size_t skip=(size_t)(offset-s->http_cursor);if(skip>from_pending)skip=from_pending;s->http_pending_at+=skip;s->http_cursor+=skip;continue;}
        uint8_t discard[8192];size_t want=(size_t)(offset-s->http_cursor);if(want>sizeof discard)want=sizeof discard;ssize_t n=recv(fd,discard,want,0);if(n<0){if(errno==EINTR)continue;http_diag("skip-to-offset failed: errno=%d",errno);close(fd);s->http_fd=-1;return -1;}if(!n){http_diag("connection ended while skipping to offset");close(fd);s->http_fd=-1;return -1;}s->http_cursor+=(uint64_t)n;}
    return 0;
}
static int http_stream_open(struct smb_stream *s){return http_connect_at(s,0);}
static int http_stream_read(struct smb_stream *s,uint8_t *out,size_t want,uint64_t offset) {
    if(!want)return 0;if(s->http_fd<0||offset!=s->http_cursor)if(http_connect_at(s,offset))return -1;
    size_t done=0;int retried=0;
    while(done<want){size_t pending=s->http_pending_used-s->http_pending_at;if(pending){size_t take=want-done;if(take>pending)take=pending;memcpy(out+done,s->http_pending+s->http_pending_at,take);s->http_pending_at+=take;s->http_cursor+=take;done+=take;continue;}ssize_t n=recv(s->http_fd,out+done,want-done,0);if(n<0&&errno==EINTR)continue;
        if(n<=0){if(retried++||http_connect_at(s,offset+done)){http_diag("body read failed offset=%llu got=%zu errno=%d",(unsigned long long)offset,done,errno);return -1;}continue;}
        done+=(size_t)n;s->http_cursor+=(uint64_t)n;
    }
    return (int)done;
}

static void *smb_fill(void *arg) {
    struct smb_stream *s=arg; uint8_t *tmp=malloc(VR_SMB_CHUNK);
    if(!tmp){pthread_mutex_lock(&s->mutex);s->failed=1;pthread_cond_broadcast(&s->changed);pthread_mutex_unlock(&s->mutex);return NULL;}
    for(;;) {
        pthread_mutex_lock(&s->mutex);
        /* At end of data, stay alive and wait: a decoder seek (dr_mp3 probes tags at the end, then seeks back)
           must find a worker to refill the ring. Exiting here left net_read() waiting forever. */
        while(!s->stop && (s->used==VR_RING_BYTES || s->read_at>=s->size)){
            if(s->read_at>=s->size && !s->eof){s->eof=1;pthread_cond_broadcast(&s->changed);}
            pthread_cond_wait(&s->changed,&s->mutex);
        }
        if(s->stop){pthread_mutex_unlock(&s->mutex);break;}
        size_t space=VR_RING_BYTES-s->used; size_t chunk=space<VR_SMB_CHUNK?space:VR_SMB_CHUNK;
        uint64_t remain=s->size-s->read_at;if(chunk>remain)chunk=(size_t)remain;
        uint64_t request_at=s->read_at;size_t at=(size_t)((s->consumed+s->used)%VR_RING_BYTES);size_t first=VR_RING_BYTES-at;if(first>chunk)first=chunk;
        pthread_mutex_unlock(&s->mutex);
        if(!chunk)continue;
        if(!s->http){uint32_t max=smb2_get_max_read_size(s->ctx);if(max&&chunk>max)chunk=max;}
        int n=s->http?http_stream_read(s,tmp,chunk,request_at):smb2_pread(s->ctx,s->fh,tmp,(uint32_t)chunk,request_at);
        if(n<=0){pthread_mutex_lock(&s->mutex);s->failed=1;pthread_cond_broadcast(&s->changed);pthread_mutex_unlock(&s->mutex);break;}
        pthread_mutex_lock(&s->mutex);
        if(s->read_at!=request_at){pthread_mutex_unlock(&s->mutex);continue;} /* discard stale pre-seek completion */
        if(s->stop){pthread_mutex_unlock(&s->mutex);break;}
        /* Split at the ring end: only `first` bytes fit before it (the old copy wrote all n there: heap overflow). */
        size_t head=(size_t)n<first?(size_t)n:first;memcpy(s->ring+at,tmp,head);if((size_t)n>head)memcpy(s->ring,tmp+head,(size_t)n-head);s->used+=(size_t)n;s->read_at+=(size_t)n;pthread_cond_broadcast(&s->changed);pthread_mutex_unlock(&s->mutex);
    }
    free(tmp);pthread_mutex_lock(&s->mutex);s->eof=1;pthread_cond_broadcast(&s->changed);pthread_mutex_unlock(&s->mutex);return NULL;
}
static size_t net_read(void *u,void *out,size_t n) {
    struct smb_stream*s=u;size_t done=0;uint8_t*d=out;
    while(done<n){pthread_mutex_lock(&s->mutex);while(!s->used&&!s->eof&&!s->failed&&!s->stop)pthread_cond_wait(&s->changed,&s->mutex);size_t take=n-done;if(take>s->used)take=s->used;size_t at=(size_t)(s->consumed%VR_RING_BYTES),first=VR_RING_BYTES-at;if(first>take)first=take;if(first)memcpy(d+done,s->ring+at,first);if(take>first)memcpy(d+done+first,s->ring,take-first);s->used-=take;s->consumed+=take;pthread_cond_broadcast(&s->changed);int end=s->eof||s->failed||s->stop;pthread_mutex_unlock(&s->mutex);done+=take;if(!take&&end)break;}
    return done;
}
/* origin: 0 set, 1 current, 2 end. A forward seek inside what is already buffered (e.g. skipping an ID3v2 tag)
   just advances the ring; anything else drops the ring and the worker refills from the new offset. */
static int net_seek_to(struct smb_stream*s,int off,int origin){
    pthread_mutex_lock(&s->mutex);
    int64_t b=(origin==0?0:origin==2?(int64_t)s->size:(int64_t)s->consumed)+off;
    if(b<0||(uint64_t)b>s->size){pthread_mutex_unlock(&s->mutex);return 0;}
    uint64_t t=(uint64_t)b;
    if(t>=s->consumed&&t-s->consumed<=s->used&&!s->failed){s->used-=(size_t)(t-s->consumed);s->consumed=t;}
    else{s->used=0;s->consumed=s->read_at=t;s->failed=0;}
    s->eof=s->read_at>=s->size;
    pthread_cond_broadcast(&s->changed);pthread_mutex_unlock(&s->mutex);return 1;
}
static drmp3_bool32 net_seek_mp3(void*u,int off,drmp3_seek_origin o){return net_seek_to(u,off,o==DRMP3_SEEK_SET?0:o==DRMP3_SEEK_END?2:1);}
static drmp3_bool32 net_tell_mp3(void*u,drmp3_int64*p){*p=(drmp3_int64)((struct smb_stream*)u)->consumed;return 1;}
static drflac_bool32 net_seek_flac(void*u,int off,drflac_seek_origin o){return net_seek_to(u,off,o==DRFLAC_SEEK_SET?0:o==DRFLAC_SEEK_END?2:1);}
static drflac_bool32 net_tell_flac(void*u,drflac_int64*p){*p=(drflac_int64)((struct smb_stream*)u)->consumed;return 1;}
static drwav_bool32 net_seek_wav(void*u,int off,drwav_seek_origin o){return net_seek_to(u,off,o==DRWAV_SEEK_SET?0:o==DRWAV_SEEK_END?2:1);}
static drwav_bool32 net_tell_wav(void*u,drwav_int64*p){*p=(drwav_int64)((struct smb_stream*)u)->consumed;return 1;}

struct vr_dec {
    int kind;                                  // 1 mp3, 2 flac, 3 wav, 4 ogg
    unsigned ch;
    drmp3 mp3;
    drflac *flac;
    drwav wav;
    stb_vorbis *ogg;
    struct smb_stream *smb;
};

static int ext_is(const char *p, const char *e) {
    size_t n = strlen(p), m = strlen(e);
    return n > m && !strcasecmp(p + n - m, e);
}

int vr_is_audio(const char *p) {
    return ext_is(p, ".mp3") || ext_is(p, ".flac") || ext_is(p, ".wav") || ext_is(p, ".ogg");
}

vr_dec *vr_open(const char *path, unsigned *rate, unsigned *ch) {
    vr_dec *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    if (!strncmp(path,"smb://",6) || !strncmp(path,"http://",7)) {
        int is_http=!strncmp(path,"http://",7);
        if(!is_http&&!g_smb){free(d);return NULL;}
        struct smb_stream*s=calloc(1,sizeof *s);if(!s){free(d);return NULL;}d->smb=s;s->http_fd=-1;
        s->http=is_http;s->ctx=is_http?NULL:g_smb;
        if(is_http){if(strlen(path)>=sizeof s->url)goto smb_fail;snprintf(s->url,sizeof s->url,"%s",path);if(http_stream_open(s)||s->size>VR_FILE_LIMIT)goto smb_fail;}
        else {const char *remote=strchr(path+6,'/');if(!remote)goto smb_fail;remote=strchr(remote+1,'/');if(!remote)goto smb_fail;remote++;s->fh=smb2_open(g_smb,remote,O_RDONLY);struct smb2_stat_64 st;if(!s->fh||smb2_fstat(g_smb,s->fh,&st)||st.smb2_type!=SMB2_TYPE_FILE||st.smb2_size>VR_FILE_LIMIT)goto smb_fail;s->size=st.smb2_size;}
        s->ring=malloc(VR_RING_BYTES);if(!s->ring)goto smb_fail;
        if(pthread_mutex_init(&s->mutex,NULL))goto smb_fail;
        if(pthread_cond_init(&s->changed,NULL)){pthread_mutex_destroy(&s->mutex);goto smb_fail;}
        s->sync_ready=1;
        if(pthread_create(&s->worker,NULL,smb_fill,s))goto smb_fail;
        s->worker_started=1;
        /* HTTP is one forward GET: no tell callback, so dr_mp3 skips its end-of-file ID3v1/APE probe, which would
           otherwise read the whole file through a reconnect before the first sample (tags are not needed here). */
        if(ext_is(path,".mp3")&&drmp3_init(&d->mp3,(drmp3_read_proc)net_read,net_seek_mp3,is_http?NULL:net_tell_mp3,NULL,s,NULL)){d->kind=1;*rate=d->mp3.sampleRate;*ch=d->mp3.channels;}
        else if(ext_is(path,".flac")&&(d->flac=drflac_open((drflac_read_proc)net_read,net_seek_flac,net_tell_flac,s,NULL))){d->kind=2;*rate=d->flac->sampleRate;*ch=d->flac->channels;}
        else if(ext_is(path,".wav")&&drwav_init(&d->wav,(drwav_read_proc)net_read,net_seek_wav,net_tell_wav,s,NULL)){d->kind=3;*rate=d->wav.sampleRate;*ch=d->wav.channels;}
        /* stb_vorbis uses push-data rather than callback I/O; network OGG remains disabled for now. */
        else {if(is_http)http_diag("audio decoder initialization failed for %s",path);goto smb_fail;}
    } else if (ext_is(path, ".mp3") && drmp3_init_file(&d->mp3, path, NULL)) {
        d->kind = 1; *rate = d->mp3.sampleRate; *ch = d->mp3.channels;
    } else if (ext_is(path, ".flac") && (d->flac = drflac_open_file(path, NULL))) {
        d->kind = 2; *rate = d->flac->sampleRate; *ch = d->flac->channels;
    } else if (ext_is(path, ".wav") && drwav_init_file(&d->wav, path, NULL)) {
        d->kind = 3; *rate = d->wav.sampleRate; *ch = d->wav.channels;
    } else if (ext_is(path, ".ogg")) {
        int err = 0;
        d->ogg = stb_vorbis_open_filename(path, &err, NULL);
        if (d->ogg) { stb_vorbis_info i = stb_vorbis_get_info(d->ogg); d->kind = 4; *rate = i.sample_rate; *ch = (unsigned)i.channels; }
    }
    if (!d->kind || !*ch || !*rate) { free(d); return NULL; }
    d->ch = *ch;
    return d;
smb_fail:
    if(d->smb){struct smb_stream*s=d->smb;if(s->worker_started){pthread_mutex_lock(&s->mutex);s->stop=1;pthread_cond_broadcast(&s->changed);pthread_mutex_unlock(&s->mutex);pthread_join(s->worker,NULL);}if(s->http_fd>=0)close(s->http_fd);if(s->fh)smb2_close(s->ctx,s->fh);if(s->sync_ready){pthread_mutex_destroy(&s->mutex);pthread_cond_destroy(&s->changed);}if(s->ring){free(s->ring);}free(s);}free(d);return NULL;
}

long vr_read(vr_dec *d, int16_t *buf, long frames) {
    switch (d->kind) {
    case 1: return (long)drmp3_read_pcm_frames_s16(&d->mp3, (drmp3_uint64)frames, buf);
    case 2: return (long)drflac_read_pcm_frames_s16(d->flac, (drflac_uint64)frames, buf);
    case 3: return (long)drwav_read_pcm_frames_s16(&d->wav, (drwav_uint64)frames, buf);
    case 4: return (long)stb_vorbis_get_samples_short_interleaved(d->ogg, (int)d->ch, buf, (int)(frames * d->ch));
    }
    return 0;
}

void vr_close(vr_dec *d) {
    if (!d) return;
    switch (d->kind) {
    case 1: drmp3_uninit(&d->mp3); break;
    case 2: drflac_close(d->flac); break;
    case 3: drwav_uninit(&d->wav); break;
    case 4: stb_vorbis_close(d->ogg); break;
    }
    if(d->smb){struct smb_stream*s=d->smb;if(s->sync_ready){pthread_mutex_lock(&s->mutex);s->stop=1;pthread_cond_broadcast(&s->changed);pthread_mutex_unlock(&s->mutex);}if(s->worker_started)pthread_join(s->worker,NULL);if(s->http_fd>=0)close(s->http_fd);if(s->fh)smb2_close(s->ctx,s->fh);if(s->sync_ready){pthread_mutex_destroy(&s->mutex);pthread_cond_destroy(&s->changed);}free(s->ring);free(s);}
    free(d);
}

unsigned long long vr_length(vr_dec *d) {
    switch (d->kind) {
    case 1: return (unsigned long long)drmp3_get_pcm_frame_count(&d->mp3);
    case 2: return (unsigned long long)d->flac->totalPCMFrameCount;
    case 3: return (unsigned long long)d->wav.totalPCMFrameCount;
    case 4: return (unsigned long long)stb_vorbis_stream_length_in_samples(d->ogg);
    }
    return 0;
}

int vr_seek(vr_dec *d, unsigned long long frame) {
    switch (d->kind) {
    case 1: return drmp3_seek_to_pcm_frame(&d->mp3, frame) ? 0 : -1;
    case 2: return drflac_seek_to_pcm_frame(d->flac, frame) ? 0 : -1;
    case 3: return drwav_seek_to_pcm_frame(&d->wav, frame) ? 0 : -1;
    case 4: return stb_vorbis_seek(d->ogg, (unsigned)frame) ? 0 : -1;
    }
    return -1;
}
