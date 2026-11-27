/*
 * Test init for the A40's watchdog feeding: a static arm64 Mach-O with raw system calls (as
 * userland/src/hello.c), as /sbin/launchd. It never exits: it prints how long it has been running
 * every 5 seconds, sleeping in select(), so the kernel's timers and the scheduler have to work.
 */
typedef unsigned long u64;

static long
syscall5(long num, long a, long b, long c, long d, long e)
{
	register long x16 __asm__("x16") = num;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	register long x4 __asm__("x4") = e;
	__asm__ volatile ("svc #0x80" : "+r" (x0) : "r" (x16), "r" (x1), "r" (x2), "r" (x3), "r" (x4) : "memory", "cc");
	return x0;
}

#define SYS_write   4
#define SYS_open    5
#define SYS_select  93
#define O_RDWR      2

struct timeval64 { long tv_sec; int tv_usec; int pad; };

static unsigned
length(const char *s)
{
	unsigned n = 0;
	while (s[n]) {
		n++;
	}
	return n;
}

static void
put(int fd, const char *s)
{
	syscall5(SYS_write, fd, (long)s, length(s), 0, 0);
}

static void
put_number(int fd, long v)
{
	char buf[24];
	int i = sizeof(buf);
	buf[--i] = 0;
	do {
		buf[--i] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	put(fd, buf + i);
}

void
start(void)
{
	int fd = (int)syscall5(SYS_open, (long)"/dev/console", O_RDWR, 0, 0, 0);
	long secs = 0;

	put(fd, "\nalive: process 1, printing every 5 s, never exiting\n");
	for (;;) {
		struct timeval64 tv = { 5, 0, 0 };
		syscall5(SYS_select, 0, 0, 0, 0, (long)&tv);
		secs += 5;
		put(fd, "alive ");
		put_number(fd, secs);
		put(fd, " s\n");
	}
}
