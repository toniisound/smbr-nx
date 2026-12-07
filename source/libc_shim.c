/* libc_shim.c -- bionic<->newlib libc wrappers for libsotn.so. Converting
 * wrappers where the ABIs differ; matches are forwarded from imports.c.
 * MIT license; see LICENSE. */

#define _GNU_SOURCE

#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <malloc.h>
#include <time.h>
#include <sys/stat.h>
#include <dirent.h>
#include <strings.h>
#include <switch.h>

#include "config.h"
#include "libc_shim.h"
#include "util.h"

// fortify (_chk): ignore the object-size argument
void *__memcpy_chk_fake(void *dst, const void *src, size_t n, size_t dstlen) {
  (void)dstlen; return memcpy(dst, src, n);
}
void *__memmove_chk_fake(void *dst, const void *src, size_t n, size_t dstlen) {
  (void)dstlen; return memmove(dst, src, n);
}
char *__strcpy_chk_fake(char *dst, const char *src, size_t dstlen) {
  (void)dstlen; return strcpy(dst, src);
}
size_t __strlen_chk_fake(const char *s, size_t slen) {
  (void)slen; return strlen(s);
}
int __vsnprintf_chk_fake(char *s, size_t maxlen, int flag, size_t slen, const char *fmt, va_list va) {
  (void)flag; (void)slen; return vsnprintf(s, maxlen, fmt, va);
}
int __vsprintf_chk_fake(char *s, int flag, size_t slen, const char *fmt, va_list va) {
  (void)flag; (void)slen; return vsprintf(s, fmt, va);
}
ssize_t __read_chk_fake(int fd, void *buf, size_t count, size_t buflen) {
  (void)buflen; return read(fd, buf, count);
}

static int gettid_fake(void) {
  u64 id = 1;
  if (R_SUCCEEDED(svcGetThreadId(&id, CUR_THREAD_HANDLE)) && id)
    return (int)(id & 0x7fffffff);
  return 1;
}

#define ARM64_SYS_GETTID 178

long syscall_fake(long number, ...) {
  if (number == ARM64_SYS_GETTID) return gettid_fake();
  errno = ENOSYS;
  return -1;
}

void sincos_fake(double x, double *s, double *c) { *s = sin(x); *c = cos(x); }

// bionic clockids (REALTIME=0, MONOTONIC=1, ...) differ from newlib's, so the
// engine's clock_gettime(0) was rejected as EINVAL -> uncaught std::system_error.
// Translate the id; fall back to the libnx tick so it never fails. bionic and
// newlib timespec match on arm64 LP64.
int clock_gettime_fake(int clk, void *ts_) {
  struct timespec *ts = ts_;
  if (!ts) { errno = EFAULT; return -1; }
  clockid_t real = (clk == 0 || clk == 5) ? CLOCK_REALTIME : CLOCK_MONOTONIC;
  if (clock_gettime(real, ts) == 0)
    return 0;
  uint64_t ns = armTicksToNs(armGetSystemTick());
  ts->tv_sec = (int64_t)(ns / 1000000000ull);
  ts->tv_nsec = (int64_t)(ns % 1000000000ull);
  return 0;
}

void android_set_abort_message_fake(const char *msg) { (void)msg; }

size_t __ctype_get_mb_cur_max_fake(void) { return 1; }

#define BIONIC_SC_PAGESIZE 39
#define BIONIC_SC_PAGE_SIZE 40
#define BIONIC_SC_NPROCESSORS_CONF 96
#define BIONIC_SC_NPROCESSORS_ONLN 97
#define BIONIC_SC_PHYS_PAGES 98

long sysconf_fake(int name) {
  switch (name) {
    case BIONIC_SC_PAGESIZE:
    case BIONIC_SC_PAGE_SIZE: return 0x1000;
    case BIONIC_SC_NPROCESSORS_CONF:
    case BIONIC_SC_NPROCESSORS_ONLN: return 3;
    case BIONIC_SC_PHYS_PAGES: return (3ll * 1024 * 1024 * 1024) / 0x1000;
    default: return -1;
  }
}

// signals: the engine installs a crash handler we never trigger; stub them
int sigaction_fake(int sig, const void *act, void *oldact) {
  (void)sig; (void)act; (void)oldact; return 0;
}
void *signal_fake(int sig, void *handler) { (void)sig; (void)handler; return NULL; }
int sigaddset_fake(void *set, int sig) { (void)set; (void)sig; return 0; }
int sigemptyset_fake(void *set) { (void)set; return 0; }
int pthread_sigmask_fake(int how, const void *set, void *oldset) {
  (void)how; (void)set; (void)oldset; return 0;
}

// struct stat conversion (bionic aarch64 layout)
struct bionic_timespec { int64_t tv_sec; int64_t tv_nsec; };
struct bionic_stat {
  uint64_t st_dev, st_ino;
  uint32_t st_mode, st_nlink, st_uid, st_gid;
  uint64_t st_rdev, __pad1;
  int64_t st_size;
  int32_t st_blksize, __pad2;
  int64_t st_blocks;
  struct bionic_timespec st_atim, st_mtim, st_ctim;
  uint32_t __unused4, __unused5;
};

int stat_fake(const char *path, void *st) {
  struct stat in;
  char sb[640];
  path = sandbox_path(path, sb, sizeof(sb));
  char buf[640];
  const char *p = obb_resolve(path, buf, sizeof(buf));
  const int known = fs_lookup(p, &in);
  if (known < 0) { errno = ENOENT; return -1; }
  int rc = 0;
  if (!known) {
    rc = stat(p, &in);
    if (rc == 0) fs_note_stat(p, &in);
    else if (errno == ENOENT) fs_note_missing(p);
  }
#if VERBOSE_IO
  debugPrintf("stat(\"%s\"%s) -> %d\n", path, p != path ? " [obb->main.obb]" : "", rc);
#endif
  if (rc != 0) return -1;
  struct bionic_stat *out = st;
  memset(out, 0, sizeof(*out));
  out->st_dev = in.st_dev; out->st_ino = in.st_ino;
  out->st_mode = in.st_mode; out->st_nlink = in.st_nlink;
  out->st_uid = in.st_uid; out->st_gid = in.st_gid;
  out->st_rdev = in.st_rdev; out->st_size = in.st_size;
  out->st_blksize = in.st_blksize; out->st_blocks = in.st_blocks;
  out->st_atim.tv_sec = in.st_atime;
  out->st_mtim.tv_sec = in.st_mtime;
  out->st_ctim.tv_sec = in.st_ctime;
  return 0;
}

// locale: ignore the locale argument, use the C versions
void *newlocale_fake(int mask, const char *locale, void *base) {
  (void)mask; (void)locale; (void)base; return (void *)1;
}
void freelocale_fake(void *loc) { (void)loc; }
void *uselocale_fake(void *loc) { (void)loc; return (void *)1; }

long double strtold_l_fake(const char *s, char **end, void *loc) {
  (void)loc; return strtold(s, end);
}
long long strtoll_l_fake(const char *s, char **end, int base, void *loc) {
  (void)loc; return strtoll(s, end, base);
}
unsigned long long strtoull_l_fake(const char *s, char **end, int base, void *loc) {
  (void)loc; return strtoull(s, end, base);
}

int posix_memalign_fake(void **out, size_t align, size_t size) {
  void *p = memalign(align, size);
  if (!p) return ENOMEM;
  *out = p;
  return 0;
}

// stdio over the fake bionic __sF: libc++/SDL bind std streams to &__sF[N];
// these absorb accesses to those fake FILEs and forward everything else.
uint8_t fake_sF[3][0x100];

static int is_fake_file(const void *f) {
  const uint8_t *p = f, *base = (const uint8_t *)fake_sF;
  return p >= base && p < base + sizeof(fake_sF);
}

// Android-style filesystem sandbox: the app cannot touch "/" on a real
// device, and with the faked cwd of "/" godot builds cwd-derived write paths
// like "/saves/...". Rebase absolute paths that are outside the app's own
// directories into save_root; app paths (/switch/...) and device-prefixed
// paths pass through untouched.
const char *sandbox_path(const char *path, char *buf, size_t sz) {
  if (!path || path[0] != '/') return path;
  if (strncmp(path, "/switch", 7) == 0) return path;
  if (strncmp(path, "/dev", 4) == 0 || strncmp(path, "/proc", 5) == 0) return path;
  snprintf(buf, sz, "%s%s", config.save_root, path);
  return buf;
}

// /dev/urandom | /dev/random: mbedtls seeds its CTR_DRBG from it (fopen +
// fread and/or open + read). Serve both through the system csrng.
static uint8_t urandom_marker; // its address doubles as the fake FILE *
#define URANDOM_FD 0x7F0FA7E

static int is_urandom_path(const char *p) {
  return p && strncmp(p, "/dev/", 5) == 0 && strstr(p + 5, "random") != NULL;
}
static int is_urandom_file(const void *f) { return f == (const void *)&urandom_marker; }

size_t fwrite_fake(const void *ptr, size_t size, size_t n, FILE *f) {
  if (!f || !ptr) return 0;
  if (is_fake_file(f)) return n;
  return fwrite(ptr, size, n, f);
}

// NULL-safe: the engine fread()s into a malloc'd buffer without checking the
// FILE* or the buffer, so guard against a write-to-0x0 Data Abort.
size_t fread_fake(void *ptr, size_t size, size_t n, FILE *f) {
  if (!f || !ptr) return 0;
  if (is_urandom_file(f)) {
    if (size && n) randomGet(ptr, size * n);
    return n;
  }
  if (is_fake_file(f)) return 0;
  return fread(ptr, size, n, f);
}

int fputc_fake(int c, FILE *f) {
  if (!f) return -1;
  if (is_fake_file(f)) return c;
  return fputc(c, f);
}
int fflush_fake(FILE *f) {
  if (!f || is_fake_file(f) || is_urandom_file(f)) return 0;
  return fflush(f);
}
int fclose_fake(FILE *f) {
  if (!f || is_fake_file(f) || is_urandom_file(f)) return 0;
  return fclose(f);
}
int ferror_fake(FILE *f) {
  if (!f || is_fake_file(f) || is_urandom_file(f)) return 0;
  return ferror(f);
}
int fprintf_fake(FILE *f, const char *fmt, ...) {
  if (is_fake_file(f)) return 0;
  va_list va; va_start(va, fmt);
  int ret = vfprintf(f, fmt, va);
  va_end(va);
  return ret;
}
int vfprintf_fake(FILE *f, const char *fmt, va_list va) {
  if (is_fake_file(f)) return 0;
  return vfprintf(f, fmt, va);
}
int fseek_fake(FILE *f, long off, int whence) {
  if (!f || is_fake_file(f)) return -1;
  if (is_urandom_file(f)) return 0;
  return fseek(f, off, whence);
}
int putchar_fake(int c) { return c; }
int puts_fake(const char *s) { (void)s; return 0; }

// remaining FILE surface Godot/libc++ touch, with fake-std-stream guards
int is_fake_std_file(const void *f) { return is_fake_file(f); }

char *fgets_fake(char *s, int n, FILE *f) {
  if (!f || !s || is_fake_file(f) || is_urandom_file(f)) return NULL;
  return fgets(s, n, f);
}
int getc_fake(FILE *f) {
  if (is_urandom_file(f)) {
    uint8_t b;
    randomGet(&b, 1);
    return b;
  }
  if (!f || is_fake_file(f)) return -1; // EOF
  return getc(f);
}
int ungetc_fake(int c, FILE *f) {
  if (!f || is_fake_file(f) || is_urandom_file(f)) return -1;
  return ungetc(c, f);
}
void setbuf_fake(FILE *f, char *buf) {
  if (f && !is_fake_file(f) && !is_urandom_file(f)) setbuf(f, buf);
}
void rewind_fake(FILE *f) {
  if (f && !is_fake_file(f) && !is_urandom_file(f)) rewind(f);
}
// bionic fpos_t is a 64-bit offset; carry it as one
int fgetpos_fake(FILE *f, void *pos) {
  if (is_urandom_file(f)) { if (pos) *(int64_t *)pos = 0; return 0; }
  if (!f || !pos || is_fake_file(f)) return -1;
  long p = ftell(f);
  if (p < 0) return -1;
  *(int64_t *)pos = p;
  return 0;
}
int fsetpos_fake(FILE *f, const void *pos) {
  if (is_urandom_file(f)) return 0;
  if (!f || !pos || is_fake_file(f)) return -1;
  return fseek(f, (long)*(const int64_t *)pos, SEEK_SET);
}
int fseeko_fake(FILE *f, int64_t off, int whence) {
  if (is_urandom_file(f)) return 0;
  if (!f || is_fake_file(f)) return -1;
  return fseek(f, (long)off, whence);
}
int64_t ftello_fake(FILE *f) {
  if (!f || is_fake_file(f) || is_urandom_file(f)) return is_urandom_file(f) ? 0 : -1;
  return ftell(f);
}
long ftell_fake(FILE *f) {
  if (is_urandom_file(f)) return 0;
  if (!f || is_fake_file(f)) return -1;
  return ftell(f);
}
int feof_fake(FILE *f) {
  if (is_urandom_file(f)) return 0; // never runs dry
  if (!f || is_fake_file(f)) return 1;
  return feof(f);
}
int fileno_fake(FILE *f) {
  if (is_urandom_file(f)) return URANDOM_FD;
  if (!f || is_fake_file(f)) return -1;
  return fileno(f);
}
int fputs_fake(const char *s, FILE *f) {
  if (!f || is_fake_file(f)) return 0;
  return fputs(s ? s : "", f);
}
int vprintf_fake(const char *fmt, va_list va) {
#if DEBUG_LOG
  char buf[0x800];
  int n = vsnprintf(buf, sizeof(buf), fmt, va);
  debugPrintf("%s", buf);
  return n;
#else
  (void)fmt; (void)va;
  return 0;
#endif
}

// The game builds the standard Android OBB name (main.<versionCode>.<pkg>.obb)
// and opens it under getObbPath(). Our release ships it as plain "main.obb", so
// when a "main.*.obb" open fails, retry with "main.obb" in the same directory.
// Returns 1 and fills `out` when a rewrite applies.
int obb_fallback_path(const char *path, char *out, size_t outsz) {
  if (!path) return 0;
  const char *slash = strrchr(path, '/');
  const char *base = slash ? slash + 1 : path;
  size_t blen = strlen(base);
  if (strncmp(base, "main.", 5) != 0 || blen < 5 || strcmp(base + blen - 4, ".obb") != 0)
    return 0;
  if (blen == 8) return 0; // already exactly "main.obb"
  if (slash)
    snprintf(out, outsz, "%.*s/main.obb", (int)(slash - path), path);
  else
    snprintf(out, outsz, "main.obb");
  return 1;
}

// If `path` is a versioned "main.*.obb", resolve it to the shipped "main.obb"
// in the same directory (our release ships it un-versioned). No stat/access
// probe here: it's on the hot asset-load path, so keep it syscall-free.
const char *obb_resolve(const char *path, char *buf, size_t bufsz) {
  if (path && obb_fallback_path(path, buf, bufsz)) return buf;
  return path;
}

// OBB read-ahead helpers (defined below)
static int path_is_obb(const char *p);
static void obb_track(int fd);

// open() with the OBB-name fallback (PhysFS on Android opens archives via the
// POSIX open path, not fopen).
int open_fake(const char *path, int flags, ...) {
  mode_t mode = 0;
  if (flags & O_CREAT) {
    va_list ap; va_start(ap, flags); mode = (mode_t)va_arg(ap, int); va_end(ap);
  }
  if (is_urandom_path(path))
    return URANDOM_FD;
  char sb[640];
  path = sandbox_path(path, sb, sizeof(sb));
  // the caches only record which paths exist: only O_CREAT can change that
  // (writing or truncating an existing file doesn't)
  if (flags & O_CREAT)
    fs_cache_invalidate_path(path);
  else if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC))
    fs_cache_forget(path); // its size and time will change
  char buf[640];
  const char *p = ((flags & O_ACCMODE) == O_RDONLY) ? obb_resolve(path, buf, sizeof(buf)) : path;
  int fd = open(p, flags, mode);
  if (fd >= 0 && (flags & O_ACCMODE) == O_RDONLY && path_is_obb(p))
    obb_track(fd); // enable read-ahead for this OBB descriptor
#if VERBOSE_IO
  debugPrintf("open(\"%s\"%s) flags=%x -> %d\n", path, p != path ? " [obb->main.obb]" : "", flags, fd);
#endif
  return fd;
}

int access_fake(const char *path, int mode) {
  // The game's bundled PhysFS probes access("/proc") to decide whether it can
  // resolve its own executable path via readlink("/proc/self/exe"). Switch has
  // no /proc, so claim it exists and satisfy the readlink below; otherwise
  // PHYSFS_init's calcBaseDir returns NULL and PHYSFS_init fails, leaving its
  // stateLock NULL -> PHYSFS_mount then crashes locking a NULL mutex.
  if (path && strcmp(path, "/proc") == 0)
    return 0;
  char sb[640];
  path = sandbox_path(path, sb, sizeof(sb));
  char buf[640];
  const char *p = obb_resolve(path, buf, sizeof(buf));
  const int known = fs_exists(p);
  if (known < 0) { errno = ENOENT; return -1; }
  // existence and readability (FAT has no permissions) come from the caches;
  // Godot's file_exists() calls access() and then stat() for every probe
  if (known > 0 && !(mode & (W_OK | X_OK))) return 0;
  const int rc = access(p, mode);
  if (rc != 0 && errno == ENOENT) fs_note_missing(p);
  return rc;
}

// ---------------------------------------------------------------------------
// OBB read-ahead: the game reads its (stored, uncompressed) OBB through PhysFS
// with many small read()/lseek() calls. Each is a round trip to the SD card.
// We wrap read()/lseek()/close() for OBB file descriptors with a large
// per-fd read-ahead buffer, collapsing the small reads into few big ones.
// ---------------------------------------------------------------------------

#define OBB_NFD 8
#define OBB_RA_MIN (32 * 1024)
#define OBB_RA_MAX (256 * 1024)
#define OBB_BUF_SZ (OBB_RA_MAX + 0x2000) // + alignment slack

typedef struct {
  int fd;            // -1 = free slot
  off_t pos;         // logical file position
  off_t size;        // file size
  off_t buf_start;   // file offset of the buffered region
  size_t buf_len;    // valid bytes in buf
  uint8_t *buf;      // OBB_BUF_SZ, 0x1000-aligned (allocated once per slot)
  Mutex lock;
  size_t ra;         // adaptive read-ahead window (grows on sequential access)
  off_t seq_next;    // file offset expected for the next sequential read
} ObbFd;

static ObbFd s_obb[OBB_NFD];
static Mutex s_obb_table_lock;
static int s_obb_inited;

// global I/O instrumentation (per-fd is too short-lived to be meaningful)
static uint64_t g_obb_opens;    // times the OBB was opened
static uint64_t g_obb_reads;    // read() calls the game made on the OBB
static uint64_t g_obb_refills;  // actual SD reads we issued (read-ahead misses)
static uint64_t g_obb_bytes;    // bytes served to the game from the OBB
static uint64_t g_obb_sd_bytes; // bytes actually read from the SD (over-read = this - served)
static uint64_t g_fopen_calls;  // total fopen() attempts
static uint64_t g_fopen_fail;   // fopen() attempts that missed (loose-file probes)
#if DEBUG_LOG
static uint64_t g_next_bytes;   // next g_obb_bytes milestone to log at
static uint64_t g_next_fopen;   // next g_fopen_calls milestone to log at
#endif

// total bytes served from the OBB so far; the main loop samples this to detect
// "loading" (heavy OBB reads) and boost the CPU during those windows.
uint64_t obb_bytes_total(void) { return g_obb_bytes; }

static void io_maybe_log(void) {
#if DEBUG_LOG
  if (g_obb_bytes >= g_next_bytes || g_fopen_calls >= g_next_fopen) {
    g_next_bytes = g_obb_bytes + 16 * 1024 * 1024;
    g_next_fopen = g_fopen_calls + 4000;
    debugPrintf("[io] obb: opens=%llu reads=%llu refills=%llu served=%lluMB sd=%lluMB | fopen: %llu (%llu miss)\n",
                (unsigned long long)g_obb_opens, (unsigned long long)g_obb_reads,
                (unsigned long long)g_obb_refills, (unsigned long long)(g_obb_bytes >> 20),
                (unsigned long long)(g_obb_sd_bytes >> 20),
                (unsigned long long)g_fopen_calls, (unsigned long long)g_fopen_fail);
  }
#endif
}

static void obb_io_init(void) {
  if (!s_obb_inited) {
    mutexInit(&s_obb_table_lock);
    for (int i = 0; i < OBB_NFD; i++) s_obb[i].fd = -1;
    s_obb_inited = 1;
  }
}

static ObbFd *obb_find(int fd) {
  if (!s_obb_inited) return NULL;
  for (int i = 0; i < OBB_NFD; i++) if (s_obb[i].fd == fd) return &s_obb[i];
  return NULL;
}

static int path_is_obb(const char *p) {
  const char *s = strrchr(p, '/');
  s = s ? s + 1 : p;
  return strcmp(s, "main.obb") == 0;
}

static void obb_track(int fd) {
  obb_io_init();
  mutexLock(&s_obb_table_lock);
  for (int i = 0; i < OBB_NFD; i++) {
    if (s_obb[i].fd < 0) {
      if (!s_obb[i].buf) { s_obb[i].buf = memalign(0x1000, OBB_BUF_SZ); mutexInit(&s_obb[i].lock); }
      s_obb[i].pos = 0; s_obb[i].buf_start = 0; s_obb[i].buf_len = 0;
      s_obb[i].ra = OBB_RA_MIN; s_obb[i].seq_next = -1;
      struct stat st;
      s_obb[i].size = (fstat(fd, &st) == 0) ? st.st_size : 0;
      if (s_obb[i].buf) { s_obb[i].fd = fd; g_obb_opens++; } // publish last
      break;
    }
  }
  mutexUnlock(&s_obb_table_lock);
}

ssize_t read_fake(int fd, void *dst, size_t count) {
  if (fd == URANDOM_FD) {
    if (dst && count) randomGet(dst, count);
    return (ssize_t)count;
  }
  ObbFd *o = obb_find(fd);
  if (!o) return read(fd, dst, count);
  mutexLock(&o->lock);
  uint8_t *out = dst;
  size_t done = 0;
  while (done < count && o->pos < o->size) {
    if (o->pos < o->buf_start || o->pos >= o->buf_start + (off_t)o->buf_len) {
      // adaptive window: grow while the game reads sequentially, shrink on a
      // seek, so scattered tiny reads don't over-read hundreds of MB.
      if (o->pos == o->seq_next) { o->ra <<= 1; if (o->ra > OBB_RA_MAX) o->ra = OBB_RA_MAX; }
      else                        { o->ra = OBB_RA_MIN; }
      off_t start = o->pos & ~(off_t)0xFFF;         // page-align the backing read
      size_t rsize = o->ra + (size_t)(o->pos - start); // cover the alignment slack
      if (rsize > OBB_BUF_SZ) rsize = OBB_BUF_SZ;
      if (lseek(fd, start, SEEK_SET) != start) break;
      ssize_t got = read(fd, o->buf, rsize);
      if (got <= 0) break;
      o->buf_start = start; o->buf_len = (size_t)got;
      o->seq_next = start + (off_t)got;             // next sequential read lands here
      g_obb_refills++; g_obb_sd_bytes += (uint64_t)got;
    }
    size_t off = (size_t)(o->pos - o->buf_start);
    size_t avail = o->buf_len - off;
    size_t n = count - done;
    if (n > avail) n = avail;
    memcpy(out + done, o->buf + off, n);
    done += n; o->pos += n;
  }
  g_obb_reads++; g_obb_bytes += done;
  io_maybe_log();
  mutexUnlock(&o->lock);
  return (ssize_t)done;
}

off_t lseek_fake(int fd, off_t off, int whence) {
  ObbFd *o = obb_find(fd);
  if (!o) return lseek(fd, off, whence);
  mutexLock(&o->lock);
  off_t np = (whence == SEEK_SET) ? off
           : (whence == SEEK_CUR) ? o->pos + off
                                  : o->size + off; // SEEK_END
  if (np < 0) np = 0;
  o->pos = np;
  mutexUnlock(&o->lock);
  return np;
}

int close_fake(int fd) {
  if (fd == URANDOM_FD) return 0;
  ObbFd *o = obb_find(fd);
  if (o) { mutexLock(&s_obb_table_lock); o->fd = -1; mutexUnlock(&s_obb_table_lock); }
  return close(fd);
}

// readlink("/proc/self/exe" and friends): hand PhysFS a plausible absolute
// executable path so calcBaseDir yields "<data_root>/" as the base dir.
ssize_t readlink_fake(const char *path, char *buf, size_t bufsz) {
  if (path && strncmp(path, "/proc", 5) == 0) {
    int n = snprintf(buf, bufsz, "%s/smbr.nro", config.data_root);
    if (n < 0) return -1;
    if ((size_t)n > bufsz) n = (int)bufsz; // readlink returns the truncated count
    return n;
  }
  return readlink(path, buf, bufsz);
}

// Some data lives in a region/language subfolder (pspbin/eu/, pack/jp/,
// sound/xa/en/) the engine sometimes omits; retry with each inserted.
static FILE *fopen_region_fallback(const char *path, const char *mode) {
  const char *slash = strrchr(path, '/');
  if (!slash || slash == path) return NULL;
  static const char *regions[] = { "eu", "us", "jp", "en" };
  char cand[640];
  const int dirlen = (int)(slash - path);
  for (unsigned i = 0; i < sizeof(regions) / sizeof(*regions); i++) {
    snprintf(cand, sizeof(cand), "%.*s/%s/%s", dirlen, path, regions[i], slash + 1);
    FILE *f = fopen(cand, mode);
    if (f) return f;
  }
  return NULL;
}

// ---------------------------------------------------------------------------
// Filesystem lookup caches. SMB1R's resource-pack system asks "is there an
// override for this file?" in every enabled pack for nearly every resource it
// loads (FileAccess.file_exists -> stat): 5,000-40,000 probes per scene load,
// almost all answered "no", and each one costs an SD round trip (~45 us).
//
// 1. Directory listings: the first probe into a directory reads the whole
//    directory once (or learns that it doesn't exist); later probes into it are
//    answered from memory. FAT names are case-insensitive, and so are lookups.
// 2. Negative stat cache: single paths known not to exist, for directories too
//    big to list.
//
// Every shim that can create, rename or delete something calls
// fs_cache_invalidate_path() with the path first; that drops only what the
// change can affect: cached entries at or below the path, and the listing of
// its parent directory. A generation counter keeps a listing that was being
// read during such a change from being stored.
// ---------------------------------------------------------------------------

static Mutex s_fs_lock; // zero-initialized == unlocked (libnx); guards both caches
static u32 s_fs_gen;    // bumped by every invalidation

// paths with and without the default "sdmc:" device name are the same file
static const char *fs_key(const char *p) {
  return strncasecmp(p, "sdmc:", 5) == 0 ? p + 5 : p;
}

static u32 ci_hash(const char *p, size_t n) {
  u32 h = 2166136261u;
  for (size_t i = 0; i < n && p[i]; i++) {
    unsigned c = (u8)p[i];
    if (c >= 'A' && c <= 'Z') c += 32;
    h ^= c;
    h *= 16777619u;
  }
  return h;
}

// absolute, ASCII-only, no "//", "/./" or "/../" (FAT also folds the case of
// non-ASCII names; strcasecmp doesn't, so those are never cached by listing)
static int path_plain(const char *p) {
  if (p[0] != '/') return 0;
  for (const char *c = p; *c; c++) {
    if ((u8)*c >= 0x80) return 0;
    if (c[0] == '/' && (c[1] == '/' || (c[1] == '.' && (!c[2] || c[2] == '/' || (c[2] == '.' && (!c[3] || c[3] == '/'))))))
      return 0;
  }
  return 1;
}

// key k (n chars, case-insensitive) is p or lies below p
static int key_under(const char *k, const char *p, size_t n) {
  return strncasecmp(k, p, n) == 0 && (k[n] == 0 || k[n] == '/');
}

// ---- path table: open addressing, cleared when 3/4 full ----
// Each entry is a path known not to exist (st == NULL) or a path's cached stat
// result. 65536 slots: a scene load with several resource packs probes
// 5,000-60,000 paths (most of them found in BaseAssets), and the table starts
// over at 3/4 full
#define FSCACHE_N 65536
typedef struct { char *path; struct stat *st; } FsEnt;
static FsEnt s_ent[FSCACHE_N];
static int s_ent_n;

static u32 ent_home(const char *path) {
  return ci_hash(fs_key(path), (size_t)-1) & (FSCACHE_N - 1);
}

static int ent_find_locked(const char *path) {
  const char *k = fs_key(path);
  for (u32 i = ent_home(path), probes = 0; probes < FSCACHE_N; i = (i + 1) & (FSCACHE_N - 1), probes++) {
    if (!s_ent[i].path) return -1;
    if (!strcasecmp(fs_key(s_ent[i].path), k)) return (int)i;
  }
  return -1;
}

// takes ownership of dup and st
static void ent_insert_locked(char *dup, struct stat *st) {
  const char *k = fs_key(dup);
  for (u32 i = ent_home(dup), probes = 0; probes < FSCACHE_N; i = (i + 1) & (FSCACHE_N - 1), probes++) {
    FsEnt *e = &s_ent[i];
    if (!e->path) { e->path = dup; e->st = st; s_ent_n++; return; }
    if (!strcasecmp(fs_key(e->path), k)) { free(e->st); e->st = st; free(dup); return; }
  }
  free(dup);
  free(st);
}

static void ent_clear_locked(void) {
  for (int i = 0; i < FSCACHE_N; i++) {
    free(s_ent[i].path); free(s_ent[i].st);
    s_ent[i].path = NULL; s_ent[i].st = NULL;
  }
  s_ent_n = 0;
}

// delete slot i, shifting later entries of the probe run back (linear probing
// can't have holes inside a run)
static void ent_remove_at_locked(u32 i) {
  free(s_ent[i].path); free(s_ent[i].st);
  s_ent[i].path = NULL; s_ent[i].st = NULL;
  s_ent_n--;
  for (u32 j = (i + 1) & (FSCACHE_N - 1); s_ent[j].path; j = (j + 1) & (FSCACHE_N - 1)) {
    const u32 h = ent_home(s_ent[j].path);
    // move j into the hole at i unless its home lies cyclically in (i, j]
    const int stays = (i <= j) ? (i < h && h <= j) : (i < h || h <= j);
    if (!stays) {
      s_ent[i] = s_ent[j];
      s_ent[j].path = NULL; s_ent[j].st = NULL;
      i = j;
    }
  }
}

static void ent_insert_new_locked(char *dup, struct stat *st) {
  if (s_ent_n >= FSCACHE_N * 3 / 4) ent_clear_locked(); // keep probing short
  ent_insert_locked(dup, st);
}

// ---- directory listings: chained hash of directories ----
#define DL_BUCKETS   4096
#define DL_MAX_DIRS  16384 // beyond this, start over
#define DL_MAX_NAMES 4096  // bigger directories aren't listed (real stat)

enum { DL_MISSING, DL_LISTED, DL_UNLISTED };

typedef struct DirList {
  struct DirList *next;
  u32 hash;     // ci_hash of the key
  int state;
  u32 cap;      // name slots, a power of two (DL_LISTED only)
  char **names; // open-addressing set of entry names
  char dir[];   // directory path as probed (key: fs_key(dir))
} DirList;

static DirList *s_dl[DL_BUCKETS];
static int s_dl_n;

static void dl_free(DirList *d) {
  if (d->names) {
    for (u32 i = 0; i < d->cap; i++) free(d->names[i]);
    free(d->names);
  }
  free(d);
}

static void dl_clear_locked(void) {
  for (int b = 0; b < DL_BUCKETS; b++) {
    DirList *d = s_dl[b];
    while (d) { DirList *n = d->next; dl_free(d); d = n; }
    s_dl[b] = NULL;
  }
  s_dl_n = 0;
}

static DirList *dl_find_locked(const char *key, size_t n, u32 h) {
  for (DirList *d = s_dl[h & (DL_BUCKETS - 1)]; d; d = d->next) {
    if (d->hash != h) continue;
    const char *k = fs_key(d->dir);
    if (strlen(k) == n && strncasecmp(k, key, n) == 0) return d;
  }
  return NULL;
}

static int dl_has_name(const DirList *d, const char *name) {
  const u32 m = d->cap - 1;
  for (u32 i = ci_hash(name, (size_t)-1) & m, probes = 0; probes < d->cap; i = (i + 1) & m, probes++) {
    if (!d->names[i]) return 0;
    if (!strcasecmp(d->names[i], name)) return 1;
  }
  return 0;
}

static void dl_add_name(DirList *d, const char *name) {
  const u32 m = d->cap - 1;
  for (u32 i = ci_hash(name, (size_t)-1) & m;; i = (i + 1) & m) {
    if (!d->names[i]) { d->names[i] = strdup(name); return; }
    if (!strcasecmp(d->names[i], name)) return;
  }
}

// read a directory (no lock held: this is the SD access)
static DirList *dl_build(const char *dir, size_t n, u32 h) {
  DirList *d = calloc(1, sizeof(*d) + n + 1);
  if (!d) return NULL;
  memcpy(d->dir, dir, n);
  d->hash = h;
  DIR *dp = opendir(d->dir);
  if (!dp) {
    d->state = (errno == ENOENT || errno == ENOTDIR) ? DL_MISSING : DL_UNLISTED;
    return d;
  }
  // collect first, then size the set (load factor <= 1/2)
  u32 cnt = 0, alloc = 64;
  char **tmp = malloc(alloc * sizeof(*tmp));
  struct dirent *de = NULL;
  while (tmp && (de = readdir(dp)) != NULL) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    if (cnt == DL_MAX_NAMES) { cnt++; break; }
    if (cnt == alloc) {
      char **t2 = realloc(tmp, (alloc *= 2) * sizeof(*tmp));
      if (!t2) break;
      tmp = t2;
    }
    if (!(tmp[cnt] = strdup(de->d_name))) break;
    cnt++;
  }
  const int complete = tmp && de == NULL; // read to the end, no allocation failure
  closedir(dp);
  if (complete) {
    u32 cap = 16;
    while (cap < cnt * 2) cap *= 2;
    d->names = calloc(cap, sizeof(*d->names));
    if (d->names) {
      d->cap = cap;
      d->state = DL_LISTED;
      for (u32 i = 0; i < cnt; i++) dl_add_name(d, tmp[i]);
    }
  }
  if (!d->names) d->state = DL_UNLISTED;
  if (tmp) {
    for (u32 i = 0; i < cnt && i < DL_MAX_NAMES; i++) free(tmp[i]);
    free(tmp);
  }
  return d;
}

// what the listing of path's directory says about it
enum { DLQ_DIR_MISSING = -2, DLQ_NAME_MISSING = -1, DLQ_UNKNOWN = 0, DLQ_PRESENT = 1 };

static int dl_answer(const DirList *d, const char *name) {
  if (d->state == DL_MISSING) return DLQ_DIR_MISSING;
  if (d->state != DL_LISTED) return DLQ_UNKNOWN;
  return dl_has_name(d, name) ? DLQ_PRESENT : DLQ_NAME_MISSING;
}

static int dl_query(const char *path) {
  const char *key = fs_key(path);
  if (!path_plain(key)) return DLQ_UNKNOWN;
  const char *slash = strrchr(key, '/');
  if (slash == key || !slash[1]) return DLQ_UNKNOWN; // top-level entry, or a trailing '/'
  const char *name = slash + 1;
  const size_t kn = (size_t)(slash - key);         // the directory's key
  const size_t dn = (size_t)(slash - path);        // the directory as probed
  const u32 h = ci_hash(key, kn);

  mutexLock(&s_fs_lock);
  DirList *d = dl_find_locked(key, kn, h);
  if (!d) {
    const u32 gen = s_fs_gen;
    mutexUnlock(&s_fs_lock);
    DirList *nd = dl_build(path, dn, h);
    if (!nd) return DLQ_UNKNOWN;
    mutexLock(&s_fs_lock);
    d = dl_find_locked(key, kn, h);
    if (d || s_fs_gen != gen) {
      // another thread listed it first, or something changed meanwhile:
      // answer from what was just read, but only store a still-valid listing
      if (!d) {
        mutexUnlock(&s_fs_lock);
        const int r = dl_answer(nd, name);
        dl_free(nd);
        return r;
      }
      dl_free(nd);
    } else {
      if (s_dl_n >= DL_MAX_DIRS) dl_clear_locked();
      DirList **b = &s_dl[h & (DL_BUCKETS - 1)];
      nd->next = *b;
      *b = nd;
      s_dl_n++;
      d = nd;
    }
  }
  const int r = dl_answer(d, name);
  mutexUnlock(&s_fs_lock);
  return r;
}

int fs_lookup(const char *path, struct stat *out) {
  if (!path) return 0;
  mutexLock(&s_fs_lock);
  const int i = ent_find_locked(path);
  int r = 0;
  if (i >= 0) {
    if (s_ent[i].st) { if (out) *out = *s_ent[i].st; r = 1; }
    else r = -1;
  }
  mutexUnlock(&s_fs_lock);
  if (r) return r;
  return dl_query(path) < 0 ? -1 : 0;
}

int fs_exists(const char *path) {
  if (!path) return 0;
  mutexLock(&s_fs_lock);
  const int i = ent_find_locked(path);
  const int r = i < 0 ? 0 : s_ent[i].st ? 1 : -1;
  mutexUnlock(&s_fs_lock);
  if (r) return r;
  const int q = dl_query(path);
  return q < 0 ? -1 : q == DLQ_PRESENT ? 1 : 0;
}

int fs_dir_missing(const char *path) {
  return path && dl_query(path) == DLQ_DIR_MISSING;
}

void fs_note_missing(const char *path) {
  if (!path) return;
  char *dup = strdup(path);
  if (!dup) return;
  mutexLock(&s_fs_lock);
  ent_insert_new_locked(dup, NULL);
  mutexUnlock(&s_fs_lock);
}

void fs_note_stat(const char *path, const struct stat *st) {
  if (!path || !st || !(S_ISREG(st->st_mode) || S_ISDIR(st->st_mode))) return;
  // a file changed in the last few seconds may still be being written through
  // a handle opened earlier: don't freeze its size/time (FAT times are 2 s
  // granular; a clock that isn't set disables this check)
  const time_t now = time(NULL);
  if (now > 1000000000 && st->st_mtime + 4 >= now) return;
  char *dup = strdup(path);
  struct stat *c = malloc(sizeof(*c));
  if (!dup || !c) { free(dup); free(c); return; }
  *c = *st;
  mutexLock(&s_fs_lock);
  ent_insert_new_locked(dup, c);
  mutexUnlock(&s_fs_lock);
}

void fs_cache_forget(const char *path) {
  if (!path) return;
  if (!path_plain(fs_key(path))) { fs_cache_invalidate(); return; }
  mutexLock(&s_fs_lock);
  const int i = ent_find_locked(path);
  if (i >= 0) ent_remove_at_locked((u32)i);
  mutexUnlock(&s_fs_lock);
}

void fs_cache_invalidate(void) {
  mutexLock(&s_fs_lock);
  s_fs_gen++;
  ent_clear_locked();
  dl_clear_locked();
  mutexUnlock(&s_fs_lock);
}

void fs_cache_invalidate_path(const char *path) {
  if (!path || !*path) { fs_cache_invalidate(); return; }
  const char *p = fs_key(path);
  if (!path_plain(p)) { fs_cache_invalidate(); return; } // relative, unnormalized or non-ASCII
  size_t n = strlen(p);
  while (n > 1 && p[n - 1] == '/') n--;
  size_t pn = 0; // parent directory: p[0..pn)
  for (size_t i = 0; i < n; i++) if (p[i] == '/') pn = i;

  mutexLock(&s_fs_lock);
  s_fs_gen++;
  // entries at or below the path (rebuild: the table can't have holes)
  int removed = 0;
  for (int i = 0; i < FSCACHE_N; i++)
    if (s_ent[i].path && key_under(fs_key(s_ent[i].path), p, n)) {
      free(s_ent[i].path); free(s_ent[i].st);
      s_ent[i].path = NULL; s_ent[i].st = NULL;
      removed++;
    }
  if (removed) {
    FsEnt *keep = malloc((size_t)(s_ent_n - removed + 1) * sizeof(*keep));
    if (!keep) {
      ent_clear_locked();
    } else {
      int k = 0;
      for (int i = 0; i < FSCACHE_N; i++)
        if (s_ent[i].path) { keep[k++] = s_ent[i]; s_ent[i].path = NULL; s_ent[i].st = NULL; }
      s_ent_n = 0;
      for (int i = 0; i < k; i++) ent_insert_locked(keep[i].path, keep[i].st);
      free(keep);
    }
  }
  // listings of the parent directory and of anything at or below the path
  for (int b = 0; b < DL_BUCKETS; b++) {
    DirList **pp = &s_dl[b];
    while (*pp) {
      DirList *d = *pp;
      const char *k = fs_key(d->dir);
      const int parent = pn && strlen(k) == pn && strncasecmp(k, p, pn) == 0;
      if (parent || key_under(k, p, n)) {
        *pp = d->next;
        dl_free(d);
        s_dl_n--;
      } else {
        pp = &d->next;
      }
    }
  }
  mutexUnlock(&s_fs_lock);
}

// large stream buffer: the engine issues many small reads/seeks against the
// game archives and fsdev round trips dominate otherwise.

FILE *fopen_fake(const char *path, const char *mode) {
  if (!path) return NULL;
  if (is_urandom_path(path))
    return (FILE *)&urandom_marker;
  char sb[640];
  path = sandbox_path(path, sb, sizeof(sb));
  // only "w"/"a" can create a file. "r+" can't, and it's how Godot's
  // FileAccess.READ_WRITE appends (the mod loader opens its log that way for
  // every line): dropping the caches there forced every later resource-pack
  // probe back to the SD card
  if (strpbrk(mode, "wa"))
    fs_cache_invalidate_path(path);
  else if (strchr(mode, '+'))
    fs_cache_forget(path); // "r+": its size and time will change
  // read probes into a non-existent directory can't succeed -> skip the SD hit
  if (strchr(mode, 'r') && fs_dir_missing(path)) {
    g_fopen_calls++; g_fopen_fail++; io_maybe_log();
    return NULL;
  }
  FILE *f = fopen(path, mode);
  if (!f && strchr(mode, 'r')) {
    f = fopen_region_fallback(path, mode);
    if (!f) {
      char cand[640];
      if (obb_fallback_path(path, cand, sizeof(cand)))
        f = fopen(cand, mode);
    }
  }
  if (f && strchr(mode, 'r'))
    setvbuf(f, NULL, _IOFBF, 64 * 1024);
  g_fopen_calls++;
  if (!f) g_fopen_fail++;
  io_maybe_log();
#if VERBOSE_IO
  debugPrintf("fopen(\"%s\", \"%s\") -> %p\n", path, mode, (void *)f);
#endif
  return f;
}

// ANativeWindow -> NWindow: hand SDL the real Switch window so mesa's
// eglCreateWindowSurface lands on it.
void *ANativeWindow_fromSurface_fake(void *env, void *surface) {
  (void)env; (void)surface;
  NWindow *win = nwindowGetDefault();
  nwindowSetDimensions(win, screen_width, screen_height);
  return win;
}
void ANativeWindow_release_fake(void *win) { (void)win; }
int ANativeWindow_setBuffersGeometry_fake(void *win, int w, int h, int format) {
  (void)format;
  if (w > 0 && h > 0) nwindowSetDimensions((NWindow *)win, w, h);
  return 0;
}

// POSIX semaphores via pointer indirection (bionic sem_t is 16 bytes on LP64,
// so a heap FakeSem* fits in the caller's storage)
typedef struct { Semaphore sem; } FakeSem;

int sem_init_fake(void **s, int pshared, unsigned int value) {
  (void)pshared;
  FakeSem *fs = calloc(1, sizeof(*fs));
  if (!fs) return -1;
  semaphoreInit(&fs->sem, value);
  *s = fs;
  return 0;
}
int sem_destroy_fake(void **s) {
  if (s && *s) { free(*s); *s = NULL; }
  return 0;
}
int sem_post_fake(void **s) {
  if (s && *s) semaphoreSignal(&((FakeSem *)*s)->sem);
  return 0;
}
int sem_wait_fake(void **s) {
  if (s && *s) semaphoreWait(&((FakeSem *)*s)->sem);
  return 0;
}
int sem_trywait_fake(void **s) {
  if (s && *s && semaphoreTryWait(&((FakeSem *)*s)->sem)) return 0;
  errno = EAGAIN;
  return -1;
}
int sem_getvalue_fake(void **s, int *val) {
  *val = (s && *s) ? (int)((FakeSem *)*s)->sem.count : 0;
  return 0;
}
