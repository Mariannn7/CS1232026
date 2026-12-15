// SPDX-License-Identifier: GPL-2.0
/*
 * lab13ctl — програма простору користувача для перевірки драйвера
 * lab13_ring (ЛР 13). Звертається до пристрою тими самими системними
 * викликами, що й до звичайного файла: open, read, write, poll, ioctl.
 *
 *   lab13ctl stats    DEV          статистика (ioctl LAB13_IOC_GET_STATS)
 *   lab13ctl clear    DEV          очистити буфер (LAB13_IOC_CLEAR)
 *   lab13ctl resize   DEV N        новий розмір буфера (LAB13_IOC_RESIZE)
 *   lab13ctl poll     DEV          що каже poll() зараз: можна читати? писати?
 *   lab13ctl nonblock DEV          O_NONBLOCK: порожній і повний буфер
 *   lab13ctl efault   DEV          погані вказівники і невідома команда ioctl
 *   lab13ctl wake     DEV          epoll чекає, інший процес пише через 200 мс
 *   lab13ctl bench    DEV|pipe BS MB   письменник і читач, порції по BS байтів
 *   lab13ctl wbench   FILE BS MB [direct]  записати MB МіБ нулів порціями по BS
 *                                  (direct — O_DIRECT, повз сторінковий кеш)
 *
 * Кожна команда друкує один рядок «команда ключ=значення ...».
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "lab13_ioctl.h"

static const char *ename(int e)
{
	switch (e) {
	case 0: return "OK";
	case EAGAIN: return "EAGAIN";
	case EFAULT: return "EFAULT";
	case ENOTTY: return "ENOTTY";
	case EINVAL: return "EINVAL";
	case EBUSY: return "EBUSY";
	case EINTR: return "EINTR";
	case ENOMEM: return "ENOMEM";
	default: return strerror(e);
	}
}

static int xopen(const char *path, int flags)
{
	int fd = open(path, flags);

	if (fd < 0) {
		fprintf(stderr, "lab13ctl: %s: %s\n", path, strerror(errno));
		exit(1);
	}
	return fd;
}

static double now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static int cmd_stats(const char *dev)
{
	struct lab13_stats st;
	int fd = xopen(dev, O_RDONLY | O_NONBLOCK);

	if (ioctl(fd, LAB13_IOC_GET_STATS, &st) < 0) {
		printf("stats error=%s\n", ename(errno));
		return 1;
	}
	printf("stats minor=%u size=%u used=%u opens=%u bytes_read=%llu bytes_written=%llu "
	       "reads_blocked=%u writes_blocked=%u\n", st.minor, st.size, st.used, st.opens,
	       (unsigned long long)st.bytes_read, (unsigned long long)st.bytes_written,
	       st.reads_blocked, st.writes_blocked);
	return 0;
}

static int cmd_simple(const char *dev, unsigned long req, const char *name, __u32 *arg)
{
	int fd = xopen(dev, O_RDONLY | O_NONBLOCK);
	int r = arg ? ioctl(fd, req, arg) : ioctl(fd, req);

	printf("%s result=%s\n", name, ename(r < 0 ? errno : 0));
	return r < 0;
}

static int cmd_poll(const char *dev)
{
	struct pollfd p = { .fd = xopen(dev, O_RDWR | O_NONBLOCK), .events = POLLIN | POLLOUT };
	int r = poll(&p, 1, 0);

	printf("poll ready=%d in=%d out=%d\n", r, !!(p.revents & POLLIN), !!(p.revents & POLLOUT));
	return r < 0;
}

static int cmd_nonblock(const char *dev)
{
	int fd = xopen(dev, O_RDWR | O_NONBLOCK);
	char b[512];
	long filled = 0;
	ssize_t r;
	int rerr, werr;

	memset(b, 'x', sizeof(b));
	ioctl(fd, LAB13_IOC_CLEAR);
	r = read(fd, b, sizeof(b));
	rerr = r < 0 ? errno : 0;
	for (;;) {
		r = write(fd, b, sizeof(b));
		if (r < 0)
			break;
		filled += r;
		if (filled > (2L << 20))	/* драйвер ніколи не каже «повно» */
			break;
	}
	werr = r < 0 ? errno : 0;
	printf("nonblock read=%s filled=%ld write=%s\n", ename(rerr), filled, ename(werr));
	ioctl(fd, LAB13_IOC_CLEAR);
	return !(rerr == EAGAIN && werr == EAGAIN);
}

/* Адреса, яку жоден процес не відображає; volatile — щоб компілятор не «знав» її. */
static void *volatile bad_ptr = (void *)16;

static int cmd_efault(const char *dev)
{
	int fd = xopen(dev, O_RDWR | O_NONBLOCK);
	void *bad = bad_ptr;
	int ew, er, ei, eu;

	ioctl(fd, LAB13_IOC_CLEAR);
	ew = write(fd, bad, 10) < 0 ? errno : 0;
	if (write(fd, "abc", 3) != 3)
		perror("write");
	er = read(fd, bad, 3) < 0 ? errno : 0;
	ei = ioctl(fd, LAB13_IOC_GET_STATS, bad) < 0 ? errno : 0;
	eu = ioctl(fd, _IO(LAB13_IOC_MAGIC, 99)) < 0 ? errno : 0;
	printf("efault write=%s read=%s ioctl=%s unknown=%s\n", ename(ew), ename(er), ename(ei),
	       ename(eu));
	ioctl(fd, LAB13_IOC_CLEAR);
	return !(ew == EFAULT && er == EFAULT && ei == EFAULT && eu == ENOTTY);
}

static int cmd_wake(const char *dev)
{
	int fd = xopen(dev, O_RDONLY | O_NONBLOCK);
	int ep = epoll_create1(0);
	struct epoll_event ev = { .events = EPOLLIN }, out;
	char b[64];
	double t0;
	pid_t pid;
	int n;
	ssize_t r;

	ioctl(fd, LAB13_IOC_CLEAR);
	epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
	t0 = now_ms();
	pid = fork();
	if (pid == 0) {
		int w = xopen(dev, O_WRONLY);

		usleep(200 * 1000);
		_exit(write(w, "hello", 5) == 5 ? 0 : 1);
	}
	n = epoll_wait(ep, &out, 1, 3000);
	r = n > 0 ? read(fd, b, sizeof(b)) : -1;
	printf("wake woke=%d after_ms=%.0f bytes=%zd\n", n, now_ms() - t0, r);
	waitpid(pid, NULL, 0);
	return !(n == 1 && r == 5);
}

static int cmd_bench(const char *target, long bs, long mb)
{
	long total = mb << 20, calls_r = 0, got = 0;
	char *buf = malloc(bs);
	int rfd, wfd, pfd[2], st;
	double t0, ms;
	pid_t pid;

	if (!buf || bs < 1)
		return 1;
	memset(buf, 'b', bs);
	if (strcmp(target, "pipe") == 0) {
		if (pipe(pfd) < 0)
			return 1;
		rfd = pfd[0];
		wfd = pfd[1];
	} else {
		rfd = xopen(target, O_RDONLY);
		wfd = xopen(target, O_WRONLY);
		ioctl(rfd, LAB13_IOC_CLEAR);
	}
	t0 = now_ms();
	pid = fork();
	if (pid == 0) {
		long sent = 0;

		close(rfd);
		while (sent < total) {
			ssize_t r = write(wfd, buf, total - sent < bs ? total - sent : bs);

			if (r <= 0)
				_exit(1);
			sent += r;
		}
		_exit(0);
	}
	close(wfd);
	while (got < total) {
		ssize_t r = read(rfd, buf, bs);

		if (r <= 0)
			break;
		got += r;
		calls_r++;
	}
	ms = now_ms() - t0;
	waitpid(pid, &st, 0);
	printf("bench target=%s bs=%ld bytes=%ld ms=%.0f MBps=%.1f reads=%ld "
	       "bytes_per_read=%.0f ns_per_byte=%.1f\n",
	       strcmp(target, "pipe") ? "dev" : "pipe", bs, got, ms, got / 1048576.0 / (ms / 1e3),
	       calls_r, (double)got / calls_r, ms * 1e6 / got);
	return got != total;
}

static int cmd_wbench(const char *path, long bs, long mb, int direct)
{
	long total = mb << 20, done = 0, calls = 0;
	double t0, ms;
	void *buf;
	int fd;

	if (bs < 1 || posix_memalign(&buf, 4096, bs))
		return 1;
	memset(buf, 0, bs);
	fd = open(path, O_WRONLY | O_CREAT | (direct ? O_DIRECT : 0), 0644);
	if (fd < 0) {
		printf("wbench error=%s\n", ename(errno));
		return 1;
	}
	t0 = now_ms();
	while (done < total) {
		ssize_t r = write(fd, buf, bs);

		if (r <= 0) {
			printf("wbench error=%s after=%ld\n", ename(r < 0 ? errno : ENOSPC), done);
			return 1;
		}
		done += r;
		calls++;
	}
	fsync(fd);	/* для блокового пристрою — дочекатися запису з кешу */
	ms = now_ms() - t0;
	printf("wbench file=%s bs=%ld direct=%d bytes=%ld ms=%.0f MBps=%.1f us_per_call=%.2f\n",
	       path, bs, direct, done, ms, done / 1048576.0 / (ms / 1e3), ms * 1e3 / calls);
	return 0;
}

int main(int argc, char **argv)
{
	__u32 n;

	if (argc >= 3 && !strcmp(argv[1], "stats"))
		return cmd_stats(argv[2]);
	if (argc >= 3 && !strcmp(argv[1], "clear"))
		return cmd_simple(argv[2], LAB13_IOC_CLEAR, "clear", NULL);
	if (argc >= 4 && !strcmp(argv[1], "resize")) {
		n = strtoul(argv[3], NULL, 0);
		return cmd_simple(argv[2], LAB13_IOC_RESIZE, "resize", &n);
	}
	if (argc >= 3 && !strcmp(argv[1], "poll"))
		return cmd_poll(argv[2]);
	if (argc >= 3 && !strcmp(argv[1], "nonblock"))
		return cmd_nonblock(argv[2]);
	if (argc >= 3 && !strcmp(argv[1], "efault"))
		return cmd_efault(argv[2]);
	if (argc >= 3 && !strcmp(argv[1], "wake"))
		return cmd_wake(argv[2]);
	if (argc >= 5 && !strcmp(argv[1], "wbench"))
		return cmd_wbench(argv[2], atol(argv[3]), atol(argv[4]),
				  argc >= 6 && !strcmp(argv[5], "direct"));
	if (argc >= 5 && !strcmp(argv[1], "bench"))
		return cmd_bench(argv[2], atol(argv[3]), atol(argv[4]));
	fprintf(stderr,
		"usage: lab13ctl stats|clear|poll|nonblock|efault|wake DEV\n"
		"       lab13ctl resize DEV N\n"
		"       lab13ctl bench DEV|pipe BS MB\n"
		"       lab13ctl wbench FILE BS MB [direct]\n");
	return 2;
}
