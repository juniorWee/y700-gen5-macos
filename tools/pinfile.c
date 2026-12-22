/*
 * pinfile: create an F2FS pinned file and print its physical extents (Android, aarch64, no libc).
 *
 *   pinfile create  <path> <bytes>   pin an empty file, then fallocate it (blocks never move)
 *   pinfile extents <path>           FIEMAP: "logical physical length" in bytes, one extent per line
 *   pinfile write <path> <blockdev>  stdin -> the blockdev bytes under <path>'s extents, in file order (raw:
 *                                    bypasses fscrypt/dm-default-key; FIEMAP physical = offset in <blockdev>)
 *   pinfile read <path> <blockdev> <bytes>  the same bytes back to stdout, for verification
 *
 *   pinfile grow <path> <bytes>      fallocate the pinned file up to <bytes> (its existing blocks stay put)
 *   pinfile readat <path> <blockdev> <offset> <bytes>  file bytes [offset, offset+bytes) to stdout, raw
 *   pinfile zeroat <path> <blockdev> <offset> <bytes>  zero those file bytes on the blockdev (4096-aligned)
 *
 * Build: clang --target=aarch64-linux-gnu -nostdlib -static -ffreestanding -fno-stack-protector -O2 pinfile.c -o pinfile
 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef long s64;

#define SYS_ioctl 29
#define SYS_fallocate 47
#define SYS_openat 56
#define SYS_close 57
#define SYS_read 63
#define SYS_write 64
#define SYS_pread64 67
#define SYS_pwrite64 68
#define SYS_fsync 82
#define SYS_exit 93
#define AT_FDCWD -100
#define O_RDONLY 0
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define F2FS_IOC_SET_PIN_FILE 0x4004f50dUL
#define FS_IOC_FIEMAP 0xc020660bUL
#define FIEMAP_FLAG_SYNC 1
#define FIEMAP_EXTENT_LAST 1
#define BLKGETSIZE64 0x80081272UL
#define O_WRONLY 1

static s64 sys(s64 n, s64 a, s64 b, s64 c, s64 d)
{
	register s64 x8 __asm__("x8") = n;
	register s64 x0 __asm__("x0") = a;
	register s64 x1 __asm__("x1") = b;
	register s64 x2 __asm__("x2") = c;
	register s64 x3 __asm__("x3") = d;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
	return x0;
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sys(SYS_write, 1, (s64)s, (s64)slen(s), 0); }
static void err(const char *s) { sys(SYS_write, 2, (s64)s, (s64)slen(s), 0); }
static void die(const char *s, s64 rc)
{
	char b[24]; int i = 23; u64 v = (u64)(rc < 0 ? -rc : rc);
	b[i] = 0;
	do { b[--i] = '0' + v % 10; v /= 10; } while (v);
	err(s); err(": errno "); err(&b[i]); err("\n");
	sys(SYS_exit, 1, 0, 0, 0);
}
static void num(u64 v)
{
	char b[24]; int i = 23;
	b[i] = 0;
	do { b[--i] = '0' + v % 10; v /= 10; } while (v);
	out(&b[i]);
}
static u64 parse(const char *s) { u64 v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (u64)(*s++ - '0'); return v; }
static int eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

struct fiemap_extent { u64 fe_logical, fe_physical, fe_length, fe_reserved64[2]; u32 fe_flags, fe_reserved[3]; };
struct fiemap { u64 fm_start, fm_length; u32 fm_flags, fm_mapped_extents, fm_extent_count, fm_reserved; struct fiemap_extent fm_extents[256]; };
static struct fiemap fm;


static struct { u64 logical, physical, length; } ext[8192];
static u32 next;
static u64 load_extents(const char *path)
{
	u64 start = 0, total = 0; int last = 0; s64 rc;
	s64 fd = sys(SYS_openat, AT_FDCWD, (s64)path, O_RDONLY, 0);
	if (fd < 0) die("open file", fd);
	while (!last) {
		fm.fm_start = start; fm.fm_length = ~0UL - start; fm.fm_flags = FIEMAP_FLAG_SYNC;
		fm.fm_extent_count = 256; fm.fm_mapped_extents = 0;
		if ((rc = sys(SYS_ioctl, fd, FS_IOC_FIEMAP, (s64)&fm, 0)) < 0) die("FS_IOC_FIEMAP", rc);
		if (fm.fm_mapped_extents == 0) break;
		for (u32 i = 0; i < fm.fm_mapped_extents; i++) {
			struct fiemap_extent *e = &fm.fm_extents[i];
			if (next == 8192 || e->fe_logical != total || (e->fe_physical | e->fe_length) & 4095) die("extent layout", (s64)i);
			ext[next].logical = e->fe_logical; ext[next].physical = e->fe_physical; ext[next].length = e->fe_length; next++;
			total += e->fe_length; start = e->fe_logical + e->fe_length;
			if (e->fe_flags & FIEMAP_EXTENT_LAST) last = 1;
		}
	}
	sys(SYS_close, fd, 0, 0, 0);
	return total;
}
static unsigned char buf[4 << 20];

static int run(int argc, char **argv)
{
	s64 fd, rc;

	if (argc == 4 && eq(argv[1], "create")) {
		u32 pin = 1;
		fd = sys(SYS_openat, AT_FDCWD, (s64)argv[2], O_RDWR | O_CREAT | O_EXCL, 0600);
		if (fd < 0) die("open", fd);
		if ((rc = sys(SYS_ioctl, fd, F2FS_IOC_SET_PIN_FILE, (s64)&pin, 0)) < 0) die("F2FS_IOC_SET_PIN_FILE", rc);
		if ((rc = sys(SYS_fallocate, fd, 0, 0, (s64)parse(argv[3]))) < 0) die("fallocate", rc);
		if ((rc = sys(SYS_fsync, fd, 0, 0, 0)) < 0) die("fsync", rc);
		sys(SYS_close, fd, 0, 0, 0);
		out("pinned\n");
		return 0;
	}
	if (argc == 3 && eq(argv[1], "extents")) {
		u64 start = 0, total = 0;
		int last = 0;
		fd = sys(SYS_openat, AT_FDCWD, (s64)argv[2], O_RDONLY, 0);
		if (fd < 0) die("open", fd);
		while (!last) {
			fm.fm_start = start;
			fm.fm_length = ~0UL - start;
			fm.fm_flags = FIEMAP_FLAG_SYNC;
			fm.fm_extent_count = 256;
			fm.fm_mapped_extents = 0;
			if ((rc = sys(SYS_ioctl, fd, FS_IOC_FIEMAP, (s64)&fm, 0)) < 0) die("FS_IOC_FIEMAP", rc);
			if (fm.fm_mapped_extents == 0) break;
			for (u32 i = 0; i < fm.fm_mapped_extents; i++) {
				struct fiemap_extent *e = &fm.fm_extents[i];
				num(e->fe_logical); out(" "); num(e->fe_physical); out(" "); num(e->fe_length);
				out(" 0x"); { char h[9]; for (int k = 0; k < 8; k++) h[k] = "0123456789abcdef"[(e->fe_flags >> (28 - 4 * k)) & 15]; h[8] = 0; out(h); }
				out("\n");
				total += e->fe_length;
				start = e->fe_logical + e->fe_length;
				if (e->fe_flags & FIEMAP_EXTENT_LAST) last = 1;
			}
		}
		sys(SYS_close, fd, 0, 0, 0);
		err("total "); { char b[24]; int i = 23; u64 v = total; b[i] = 0; do { b[--i] = '0' + v % 10; v /= 10; } while (v); err(&b[i]); } err("\n");
		return 0;
	}
	if (argc == 4 && eq(argv[1], "grow")) {
		fd = sys(SYS_openat, AT_FDCWD, (s64)argv[2], O_RDWR, 0);
		if (fd < 0) die("open", fd);
		if ((rc = sys(SYS_fallocate, fd, 0, 0, (s64)parse(argv[3]))) < 0) die("fallocate", rc);
		if ((rc = sys(SYS_fsync, fd, 0, 0, 0)) < 0) die("fsync", rc);
		sys(SYS_close, fd, 0, 0, 0);
		out("grown\n");
		return 0;
	}
	if (argc == 6 && (eq(argv[1], "readat") || eq(argv[1], "zeroat"))) {
		const int zeroing = argv[1][0] == 'z';
		u64 total = load_extents(argv[2]), devsize = 0, at = parse(argv[4]), want = parse(argv[5]), done = 0;
		if (at > total || want > total - at) die("range beyond the pinned file", (s64)at);
		if (zeroing && ((at | want) & 4095)) die("zeroat needs 4096-aligned offset and length", (s64)at);
		fd = sys(SYS_openat, AT_FDCWD, (s64)argv[3], zeroing ? O_RDWR : O_RDONLY, 0);
		if (fd < 0) die("open blockdev", fd);
		if ((rc = sys(SYS_ioctl, fd, BLKGETSIZE64, (s64)&devsize, 0)) < 0) die("BLKGETSIZE64", rc);
		for (u32 i = 0; i < next; i++) if (ext[i].physical + ext[i].length > devsize) die("extent beyond blockdev", (s64)i);
		if (zeroing) for (u64 k = 0; k < sizeof(buf); k++) buf[k] = 0;
		for (u32 i = 0; i < next && done < want; i++) {
			u64 pos = at + done;
			if (pos >= ext[i].logical + ext[i].length) continue;
			u64 off = pos - ext[i].logical;
			while (off < ext[i].length && done < want) {
				u64 n = ext[i].length - off; if (n > sizeof(buf)) n = sizeof(buf); if (n > want - done) n = want - done;
				if (zeroing) {
					if ((rc = sys(SYS_pwrite64, fd, (s64)buf, (s64)n, (s64)(ext[i].physical + off))) != (s64)n) die("pwrite", rc);
				} else {
					if ((rc = sys(SYS_pread64, fd, (s64)buf, (s64)n, (s64)(ext[i].physical + off))) != (s64)n) die("pread", rc);
					u64 sent = 0;
					while (sent < n) { rc = sys(SYS_write, 1, (s64)(buf + sent), (s64)(n - sent), 0); if (rc <= 0) die("write stdout", rc); sent += (u64)rc; }
				}
				off += n; done += n;
			}
		}
		if (zeroing && (rc = sys(SYS_fsync, fd, 0, 0, 0)) < 0) die("fsync", rc);
		sys(SYS_close, fd, 0, 0, 0);
		err(zeroing ? "zeroed " : "read "); { char b[24]; int k = 23; u64 v = done; b[k] = 0; do { b[--k] = '0' + v % 10; v /= 10; } while (v); err(&b[k]); } err("\n");
		return 0;
	}
	if ((argc == 4 && eq(argv[1], "write")) || (argc == 5 && eq(argv[1], "read"))) {
		const int writing = argv[1][0] == 'w';
		u64 total = load_extents(argv[2]), devsize = 0, want = writing ? total : parse(argv[4]), done = 0;
		fd = sys(SYS_openat, AT_FDCWD, (s64)argv[3], writing ? O_RDWR : O_RDONLY, 0);
		if (fd < 0) die("open blockdev", fd);
		if ((rc = sys(SYS_ioctl, fd, BLKGETSIZE64, (s64)&devsize, 0)) < 0) die("BLKGETSIZE64", rc);
		for (u32 i = 0; i < next; i++) if (ext[i].physical + ext[i].length > devsize) die("extent beyond blockdev", (s64)i);
		if (want > total) die("more bytes than the pinned file holds", (s64)want);
		for (u32 i = 0; i < next && done < want; i++) {
			u64 off = 0;
			while (off < ext[i].length && done < want) {
				u64 n = ext[i].length - off; if (n > sizeof(buf)) n = sizeof(buf); if (n > want - done) n = want - done;
				if (writing) {
					u64 got = 0;
					while (got < n) { rc = sys(SYS_read, 0, (s64)(buf + got), (s64)(n - got), 0); if (rc < 0) die("read stdin", rc); if (rc == 0) break; got += (u64)rc; }
					if (got == 0) { want = done; break; }
					if (got & 511) { for (u64 k = got; k < ((got + 4095) & ~4095UL); k++) buf[k] = 0; }
					u64 put = (got + 4095) & ~4095UL;
					if ((rc = sys(SYS_pwrite64, fd, (s64)buf, (s64)put, (s64)(ext[i].physical + off))) != (s64)put) die("pwrite", rc);
					n = got;
				} else {
					if ((rc = sys(SYS_pread64, fd, (s64)buf, (s64)n, (s64)(ext[i].physical + off))) != (s64)n) die("pread", rc);
					u64 sent = 0;
					while (sent < n) { rc = sys(SYS_write, 1, (s64)(buf + sent), (s64)(n - sent), 0); if (rc <= 0) die("write stdout", rc); sent += (u64)rc; }
				}
				off += n; done += n;
				if (writing && n < sizeof(buf) && off < ext[i].length) break;
			}
		}
		if (writing && (rc = sys(SYS_fsync, fd, 0, 0, 0)) < 0) die("fsync", rc);
		sys(SYS_close, fd, 0, 0, 0);
		err(writing ? "written " : "read "); { char b[24]; int k = 23; u64 v = done; b[k] = 0; do { b[--k] = '0' + v % 10; v /= 10; } while (v); err(&b[k]); } err("\n");
		return 0;
	}
	err("usage: pinfile create <path> <bytes> | pinfile extents <path> | pinfile write <path> <blockdev> | pinfile read <path> <blockdev> <bytes>\n");
	return 2;
}

__attribute__((naked, noreturn)) void _start(void)
{
	__asm__ volatile(
		"ldr x0, [sp]\n"
		"add x1, sp, #8\n"
		"bl entry\n");
}

__attribute__((used, noreturn)) void entry(long argc, char **argv)
{
	sys(SYS_exit, run((int)argc, argv), 0, 0, 0);
	__builtin_unreachable();
}
