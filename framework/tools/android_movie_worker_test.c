// Android ARM64/API 33: clang --target=aarch64-linux-android33 -std=c23 -O1
// -ffunction-sections -fdata-sections -Wl,--gc-sections -I runtime -I <SDL-include>
// tools/android_movie_worker_test.c runtime/platform/linux.c runtime/platform/common.c -o movie-test
// Run movie-test on Android; no media files or MediaCodec service required.
// Exact production worker/lifecycle, deterministic codec responses, no game assets.
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "movie_android.h"
static int fake_open(MovieAndroid *, const char *, int, int, int, int, const void *, size_t);
static int fake_submit(MovieAndroid *, const void *, size_t, int64_t, unsigned);
static int fake_read(MovieAndroid *, void *, size_t, int *, int64_t *, unsigned *);
static int fake_flush(MovieAndroid *);
static void fake_close(MovieAndroid *);
#define mc_open fake_open
#define mc_submit fake_submit
#define mc_read fake_read
#define mc_flush fake_flush
#define mc_close fake_close
#include "ov_movie.c"
#undef mc_open
#undef mc_submit
#undef mc_read
#undef mc_flush
#undef mc_close

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
// All fake state is protected separately: production native calls run without Movie.mu.
static pthread_mutex_t fm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fc = PTHREAD_COND_INITIALIZER;
static struct {
    int opens, submits, accepted, reads, flushes, closes, deny, allow_output;
    int block_read, entered_read, release_read, output_pos, output_count;
    int64_t pts[16];
    unsigned flags[16];
    int sizes[16];
    const void *retry_data;
    size_t retry_size;
    int64_t retry_pts;
    unsigned retry_flags;
    int retries;
} f;
static int fake_open(MovieAndroid *m, const char *mime, int w, int h, int rate, int ch, const void *csd, size_t n) {
    (void)csd; (void)n;
    pthread_mutex_lock(&fm); f.opens++; pthread_mutex_unlock(&fm);
    m->width=w; m->height=h; m->audio=!strncmp(mime,"audio/",6); m->rate=rate; m->ch=ch;
    return 1;
}
static int fake_submit(MovieAndroid *m, const void *data, size_t n, int64_t pts, unsigned flags) {
    (void)m;
    pthread_mutex_lock(&fm);
    f.submits++;
    if (f.retries) CHECK(data==f.retry_data && n==f.retry_size && pts==f.retry_pts && flags==f.retry_flags);
    if (f.deny) {
        f.retry_data=data; f.retry_size=n; f.retry_pts=pts; f.retry_flags=flags; f.retries++;
        pthread_mutex_unlock(&fm); return 0;
    }
    f.retries=0; f.accepted++;
    pthread_mutex_unlock(&fm); return 1;
}
static int fake_read(MovieAndroid *m, void *dst, size_t cap, int *bytes, int64_t *pts, unsigned *flags) {
    (void)m;
    pthread_mutex_lock(&fm);
    f.reads++;
    if (f.block_read) {
        f.entered_read=1; pthread_cond_broadcast(&fc);
        while (!f.release_read) pthread_cond_wait(&fc,&fm);
        f.block_read=0;
    }
    *bytes=0; *flags=0; *pts=0;
    int yes=f.allow_output && f.output_pos<f.output_count;
    if (yes) {
        int i=f.output_pos++;
        *bytes=f.sizes[i]; *pts=f.pts[i]; *flags=f.flags[i];
        CHECK((size_t)*bytes<=cap);
        memset(dst,0x40+i,(size_t)*bytes);
    }
    pthread_mutex_unlock(&fm); return yes;
}
static int fake_flush(MovieAndroid *m) {
    (void)m;
    pthread_mutex_lock(&fm); f.flushes++; f.output_pos=f.output_count=0; pthread_mutex_unlock(&fm); return 1;
}
static void fake_close(MovieAndroid *m) {
    pthread_mutex_lock(&fm); f.closes++; pthread_mutex_unlock(&fm); memset(m,0,sizeof *m);
}

const char *cfg_get(const char *name) { (void)name; return NULL; }
void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_fatal(const char *fmt, ...) {
    va_list ap; va_start(ap,fmt); vfprintf(stderr,fmt,ap); va_end(ap); abort();
}
uint64_t kern_now_ns(void) { return plat_now_ns(); }
int kern_core_away(void) { return 1; }
void kern_core_back(int *away) { *away=0; }
void *mem_kernel_alloc(uint64_t n, uint64_t align) { (void)align; void *p=calloc(1,(size_t)n); CHECK(p); return p; }
void mem_kernel_free(void *p, uint64_t n) { (void)n; free(p); }
uint64_t ldr_symbol(const char *name) { (void)name; abort(); }
// Only MediaData reads used by Configure are supported. Unexpected guest calls fail loudly.
uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    (void)c; CHECK(n==3);
    va_list ap; va_start(ap,n); (void)va_arg(ap,uint64_t);
    const char *key=(void *)(uintptr_t)va_arg(ap,uint64_t);
    void *out=(void *)(uintptr_t)va_arg(ap,uint64_t); va_end(ap);
    if (fn==G.md_find_string) { *(uint64_t *)out=U("video/x-vnd.on2.vp9"); return 1; }
    CHECK(fn==G.md_find_int32);
    *(int *)out=!strcmp(key,"width") || !strcmp(key,"height") ? 4 : !strcmp(key,"sample-rate") ? 48000 : 2;
    return 1;
}

static Cpu cpu(Movie *m) { Cpu c={0}; c.x[0]=m->guest; return c; }
static void entry(Movie *m, void (*fn)(Cpu *)) { Cpu c=cpu(m); fn(&c); CHECK(c.x[0]==ST_OK); }
static void configure(Movie *m) { Cpu c=cpu(m); c.x[1]=1; ov_configure(&c); CHECK(c.x[0]==ST_OK); entry(m,ov_start); }
static void init(Movie *m, int audio) {
    memset(m,0,sizeof *m); memset(&f,0,sizeof f);
    m->guest=U(m); m->format=MOVIE_FORMAT_NV12; m->mf_is_aac=audio;
    plat_mutex_init(&m->mu); plat_cond_init(&m->work); plat_cond_init(&m->idle);
    g_movies[0]=m; g_count=1; G.md_find_string=1; G.md_find_int32=2; g_ready=1;
    configure(m); m->thread=plat_thread_new(worker,m,"worker-test"); CHECK(m->thread);
}
static void finish(Movie *m) {
    entry(m,ov_stop);
    plat_mutex_lock(&m->mu); m->quit=1; plat_cond_signal(&m->work); plat_mutex_unlock(&m->mu);
    CHECK(plat_thread_join_ns(m->thread,2000000000ull)); g_movies[0]=NULL; g_count=0;
}
static int send(Movie *m, int64_t pts, unsigned flags) {
    int i=-1,left=-1; Cpu c=cpu(m); c.x[1]=U(&i); c.x[2]=U(&left); ov_acquire_input(&c); CHECK(c.x[0]==ST_OK);
    memset(m->in[i],0x5a,16);
    c=cpu(m); c.x[1]=i; c.x[2]=0; c.x[3]=16; c.x[4]=(uint64_t)pts; c.x[5]=flags; ov_send_input(&c); CHECK(c.x[0]==ST_OK); return i;
}
static void wake(Movie *m) { plat_mutex_lock(&m->mu); plat_cond_signal(&m->work); plat_mutex_unlock(&m->mu); }
static void pause_ms(int ms) { plat_sleep_ns((uint64_t)ms*1000000); }
// Bounded waits sample shared production state only under its lock.
#define WAIT_MOVIE(m, expr) do { uint64_t end=plat_now_ns()+2000000000ull; int ok=0; do { plat_mutex_lock(&(m)->mu); ok=!!(expr); plat_mutex_unlock(&(m)->mu); if(ok) break; pause_ms(1); } while(plat_now_ns()<end); CHECK(ok); } while(0)
#define WAIT_FAKE(expr) do { uint64_t end=plat_now_ns()+2000000000ull; int ok=0; do { pthread_mutex_lock(&fm); ok=!!(expr); pthread_mutex_unlock(&fm); if(ok) break; pause_ms(1); } while(plat_now_ns()<end); CHECK(ok); } while(0)
static void output_script(int count, int eos) {
    pthread_mutex_lock(&fm); f.output_pos=0; f.output_count=count;
    for(int i=0;i<count;i++) { f.pts[i]=7000+i*33000; f.sizes[i]=eos && i==count-1 ? 0 : 16; f.flags[i]=eos && i==count-1 ? MOVIE_FLAG_EOS : 0; }
    pthread_mutex_unlock(&fm);
}
static Ready take(Movie *m) {
    movie_tick(&(Cpu){0});
    Ready r={.index=-1}; int left=-1; Cpu c=cpu(m);
    c.x[1]=U(&r.index); c.x[2]=U(&r.time); c.x[3]=U(&r.flags); c.x[4]=U(&left);
    ov_acquire_output(&c); CHECK(c.x[0]==ST_OK && r.index>=0); return r;
}
static void release(Movie *m, Ready r) { Cpu c=cpu(m); c.x[1]=r.index; ov_release_output(&c); CHECK(c.x[0]==ST_OK); }

static void retry_and_drain(int audio) {
    Movie m; init(&m,audio);
    pthread_mutex_lock(&fm); f.deny=1; pthread_mutex_unlock(&fm);
    int i=send(&m,100,0);
    WAIT_FAKE(f.submits>=3);
    plat_mutex_lock(&m.mu); CHECK(m.npending==1 && m.pending[0].index==i && m.nin_free==3);
    CHECK(!m.mc_active && !m.mc_done && m.mc_prepared);
    if(audio) CHECK(m.mc_packet && m.mc_packet_len==16);
    plat_mutex_unlock(&m.mu);
    Cpu duplicate=cpu(&m); duplicate.x[1]=i; duplicate.x[3]=16; ov_send_input(&duplicate); CHECK(duplicate.x[0]==ST_ERROR);
    pthread_mutex_lock(&fm); f.deny=0; pthread_mutex_unlock(&fm); wake(&m);
    WAIT_MOVIE(&m,m.npending==0 && m.nin_free==4);
    // Codec accepts multiple inputs and returns nothing until explicitly enabled.
    send(&m,200,0); send(&m,300,MOVIE_FLAG_EOS);
    WAIT_FAKE(f.accepted==3 && f.reads>1);
    WAIT_MOVIE(&m,m.eos_in);
    plat_mutex_lock(&m.mu); CHECK(m.nready==0 && m.ndecoded==0 && m.eos_in); plat_mutex_unlock(&m.mu);
    output_script(11,1);
    pthread_mutex_lock(&fm); f.allow_output=1; pthread_mutex_unlock(&fm); wake(&m);
    WAIT_MOVIE(&m,m.nready+m.ndecoded==OUT_BUFS);
    // With all slots held, even an EOS/native output must remain inside the codec.
    pthread_mutex_lock(&fm); int reads=f.reads; CHECK(f.output_pos==8); pthread_mutex_unlock(&fm);
    pause_ms(35);
    pthread_mutex_lock(&fm); CHECK(f.reads==reads && f.output_pos==8); pthread_mutex_unlock(&fm);
    for(int k=0;k<11;k++) {
        WAIT_MOVIE(&m,m.nready+m.ndecoded>0);
        Ready r=take(&m); CHECK(r.time==7000+k*33000);
        CHECK(r.flags==(k==10 ? MOVIE_FLAG_EOS : 0));
        plat_mutex_lock(&m.mu); CHECK(m.out_bytes[r.index]==(k==10 ? 0 : 16)); if(k<10) CHECK(m.out[r.index][0]==0x40+k); plat_mutex_unlock(&m.mu);
        release(&m,r);
    }
    pause_ms(25);
    plat_mutex_lock(&m.mu); CHECK(m.nready==0 && m.ndecoded==0 && m.mc_done && !m.mc_eos_pending); plat_mutex_unlock(&m.mu);
    pthread_mutex_lock(&fm); CHECK(f.output_pos==11 && f.accepted==3); pthread_mutex_unlock(&fm);
    // Flush after EOS resets input ownership and allows the next stream on the live codec.
    entry(&m,ov_flush);
    plat_mutex_lock(&m.mu); CHECK(!m.eos_in && !m.mc_done && m.nin_free==4 && !m.mc_active); plat_mutex_unlock(&m.mu);
    output_script(1,0); send(&m,999,0); wake(&m); WAIT_MOVIE(&m,m.nready+m.ndecoded==1); release(&m,take(&m));
    // Actual Stop and Reset deconfigure; Configure/Start recreates buffers and decoder.
    entry(&m,ov_stop); CHECK(!m.configured && !m.started && !m.mc_live);
    configure(&m); output_script(1,0); send(&m,1111,0); WAIT_MOVIE(&m,m.nready+m.ndecoded==1); release(&m,take(&m));
    entry(&m,ov_reset); CHECK(!m.configured && !m.started && !m.last_error);
    configure(&m); output_script(1,0); send(&m,2222,0); WAIT_MOVIE(&m,m.nready+m.ndecoded==1); release(&m,take(&m));
    finish(&m); printf("PASS %s retry/ownership, delayed multi-output/native PTS, 8-slot pressure, final payload/EOS, flush, Stop/Reset/restart\n",audio ? "AAC" : "VP9");
}

static void quiescer(void *arg) {
    Movie *m=arg;
    plat_mutex_lock(&m->mu); int away=quiesce(m);
    CHECK(!m->busy && m->mc_paused && m->ndecoded==0 && m->nready==0);
    pthread_mutex_lock(&fm); int calls=f.reads+f.submits; pthread_mutex_unlock(&fm);
    // Deliberately release Movie.mu while still quiesced; only unlock_back may resume work.
    plat_cond_wait_ms(&m->work,&m->mu,35);
    pthread_mutex_lock(&fm); CHECK(f.reads+f.submits==calls); pthread_mutex_unlock(&fm);
    CHECK(fake_flush(&m->mc)); reset_queues(m); unlock_back(m,away);
}
static void race(void) {
    Movie m; init(&m,0); output_script(1,0);
    pthread_mutex_lock(&fm); f.allow_output=1; f.block_read=1; pthread_mutex_unlock(&fm);
    send(&m,10,0); WAIT_FAKE(f.entered_read);
    PlatThread *q=plat_thread_new(quiescer,&m,"quiesce-test"); CHECK(q);
    WAIT_MOVIE(&m,m.mc_paused && m.busy);
    pthread_mutex_lock(&fm); f.release_read=1; pthread_cond_broadcast(&fc); pthread_mutex_unlock(&fm);
    CHECK(plat_thread_join_ns(q,2000000000ull));
    plat_mutex_lock(&m.mu); CHECK(m.ndecoded==0 && m.nready==0 && !m.mc_paused && m.nin_free==4 && !m.mc_active); plat_mutex_unlock(&m.mu);
    output_script(1,0); send(&m,20,0); WAIT_MOVIE(&m,m.ndecoded==1); release(&m,take(&m));
    finish(&m); puts("PASS quiesce during unlocked codec read, stale output discarded, no native work before unlock_back, restart");
}
// Independently encode the standard single-stream AudioMuxElement, including unaligned PayloadMux.
static void put_bits(uint8_t *d, size_t *bit, unsigned v, unsigned n) {
    for (unsigned k=n; k; k--) { CHECK(*bit < 512*8); d[*bit/8] |= ((v>>(k-1))&1) << (7-*bit%8); (*bit)++; }
}
static size_t loas(uint8_t d[512], const uint8_t *raw, size_t n, int reuse) {
    memset(d,0,512); size_t bit=24;
    put_bits(d,&bit,reuse,1);
    if (!reuse) {
        put_bits(d,&bit,0,1); put_bits(d,&bit,1,1); // version 0, same-time framing
        put_bits(d,&bit,0,6); put_bits(d,&bit,0,4); put_bits(d,&bit,0,3); // one subframe/program/layer
        put_bits(d,&bit,2,5); put_bits(d,&bit,4,4); put_bits(d,&bit,2,4); // AAC-LC, 44100 Hz, stereo
        put_bits(d,&bit,0,3); // GASpecificConfig: 1024 samples, no core dependency/extension
        put_bits(d,&bit,0,3); put_bits(d,&bit,255,8); // frameLengthType, fullness
        put_bits(d,&bit,0,1); put_bits(d,&bit,0,1); // no otherData or CRC
    }
    for (size_t left=n; left>=255; left-=255) put_bits(d,&bit,255,8);
    put_bits(d,&bit,n%255,8);
    for (size_t k=0;k<n;k++) put_bits(d,&bit,raw[k],8);
    size_t len=(bit+7)/8; d[0]=0x56; d[1]=0xe0|((len-3)>>8); d[2]=len-3; return len;
}
static void aac_cases(void) {
    uint8_t raw[260], d[512], bad[512];
    for (size_t k=0;k<sizeof raw;k++) raw[k]=(uint8_t)(k*73+19);
    Movie m={.mc_aac_rate=48000,.mc_aac_ch=2,.mc_aac_freq_idx=3};
    // These raw prefixes fooled the old LATM heuristic; they must stay byte-exact.
    const uint8_t prefixes[][8]={{0x40,0x00,0x12,0x10,0,0,0,0},{0x40,0x01,0x55,0xaa,0,0,0,0}};
    for (unsigned k=0;k<2;k++) {
        CHECK(aac_prepare(&m,prefixes[k],8)); CHECK(m.mc_packet_len==8 && !memcmp(m.mc_packet,prefixes[k],8));
        free(m.mc_packet); m.mc_packet=NULL;
    }
    size_t n=loas(d,raw,sizeof raw,1);
    CHECK(!aac_prepare(&m,d,n) && !m.mc_aac_smc_done); // reuse requires a valid first config
    n=loas(d,raw,sizeof raw,0);
    // Every truncated first packet fails without committing config or allocating a packet.
    for (size_t k=2;k<n;k++) {
        memcpy(bad,d,n);
        if(k>=3) { bad[1]=0xe0|((k-3)>>8); bad[2]=k-3; } // also test truncation inside the declared element
        CHECK(!aac_prepare(&m,bad,k)); CHECK(!m.mc_aac_smc_done && !m.mc_packet);
    }
    // Flip each unsupported declaration in the original element, not a parser-generated fixture.
    const unsigned unsupported_bits[]={25,26,32,36,39,40,44,51,53,54,55,56,57,58,67,68};
    for (unsigned k=0;k<sizeof unsupported_bits/sizeof *unsupported_bits;k++) {
        memcpy(bad,d,n); unsigned b=unsupported_bits[k]; bad[b/8]^=1u<<(7-b%8);
        CHECK(!aac_prepare(&m,bad,n)); CHECK(!m.mc_aac_smc_done && !m.mc_packet);
    }
    CHECK(aac_prepare(&m,d,n)); CHECK(m.mc_aac_smc_done && m.mc_aac_rate==44100 && m.mc_aac_ch==2);
    CHECK(m.mc_packet_len==sizeof raw && !memcmp(m.mc_packet,raw,sizeof raw)); free(m.mc_packet); m.mc_packet=NULL;
    n=loas(d,raw,16,1);
    CHECK(aac_prepare(&m,d,n)); CHECK(m.mc_packet_len==16 && !memcmp(m.mc_packet,raw,16)); free(m.mc_packet); m.mc_packet=NULL;
    // Reused payload length overrun and concatenated LOAS are rejected; retained config stays valid.
    CHECK(!aac_prepare(&m,d,n-1)); d[n]=0; CHECK(!aac_prepare(&m,d,n+1));
    CHECK(m.mc_aac_smc_done && m.mc_aac_rate==44100);
    puts("PASS AAC raw preservation, standard LOAS first/reused config, unaligned 255-byte length extension, truncation/unsupported rejection");
}
int main(void) {
    alarm(20); movie_set_pace(0); aac_cases();
    retry_and_drain(0); retry_and_drain(1); race();
    puts("PASS actual Android movie worker: 3 scenarios"); return 0;
}
