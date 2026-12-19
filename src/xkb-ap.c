/*
 * xkb-ap: single static binary that turns wlan0 into the UNIHIKER soft-router
 * AP (hostapd + dnsmasq compiled in, defaults baked into their sources).
 *
 * Lifecycle: starting the process brings the AP up; SIGINT/SIGTERM/SIGQUIT
 * tears it down.  It can also run as PID 1 on a root filesystem containing
 * only this one file.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define AP_IFACE "wlan0"
#define AP_ADDR "10.1.1.1"
#define AP_MASK "255.255.255.0"
extern int hostapd_main(int argc, char *argv[]);
extern int dnsmasq_main(int argc, char **argv);

static volatile sig_atomic_t stop_requested;

static void on_stop_signal(int sig)
{
	(void) sig;
	stop_requested = 1;
}

static void install_stop_handlers(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_stop_signal;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0; /* interrupt waitpid() */
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGQUIT, &sa, NULL);
}

static void mount_minimal_fs(void)
{
	/* Needed only when running as PID 1 on an otherwise empty disk. */
	if (getpid() != 1)
		return;
	mkdir("/dev", 0755);
	mkdir("/proc", 0755);
	mkdir("/sys", 0755);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
}

static int net_setup(void)
{
	int fd;
	struct ifreq ifr;
	struct sockaddr_in *sin;

	fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		perror("xkb-ap: socket");
		return -1;
	}

	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, AP_IFACE, IFNAMSIZ - 1);

	if (ioctl(fd, SIOCGIFFLAGS, &ifr) < 0) {
		fprintf(stderr, "xkb-ap: SIOCGIFFLAGS %s: %s\n",
			AP_IFACE, strerror(errno));
		close(fd);
		return -1;
	}
	ifr.ifr_flags |= IFF_UP;
	if (ioctl(fd, SIOCSIFFLAGS, &ifr) < 0) {
		fprintf(stderr, "xkb-ap: bring %s up: %s\n",
			AP_IFACE, strerror(errno));
		close(fd);
		return -1;
	}

	sin = (struct sockaddr_in *) &ifr.ifr_addr;
	memset(sin, 0, sizeof(*sin));
	sin->sin_family = AF_INET;
	if (inet_pton(AF_INET, AP_ADDR, &sin->sin_addr) != 1 ||
	    ioctl(fd, SIOCSIFADDR, &ifr) < 0) {
		fprintf(stderr, "xkb-ap: assign %s/%s: %s\n",
			AP_ADDR, AP_MASK, strerror(errno));
		close(fd);
		return -1;
	}

	memset(sin, 0, sizeof(*sin));
	sin->sin_family = AF_INET;
	if (inet_pton(AF_INET, AP_MASK, &sin->sin_addr) != 1 ||
	    ioctl(fd, SIOCSIFNETMASK, &ifr) < 0) {
		fprintf(stderr, "xkb-ap: assign netmask %s: %s\n",
			AP_MASK, strerror(errno));
		close(fd);
		return -1;
	}

	close(fd);
	return 0;
}

static void net_teardown(void)
{
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	struct ifreq ifr;
	struct sockaddr_in *sin;

	if (fd < 0)
		return;

	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, AP_IFACE, IFNAMSIZ - 1);

	sin = (struct sockaddr_in *) &ifr.ifr_addr;
	memset(sin, 0, sizeof(*sin));
	sin->sin_family = AF_INET;
	sin->sin_addr.s_addr = htonl(INADDR_ANY);
	(void) ioctl(fd, SIOCSIFADDR, &ifr);

	if (ioctl(fd, SIOCGIFFLAGS, &ifr) == 0) {
		ifr.ifr_flags &= ~IFF_UP;
		(void) ioctl(fd, SIOCSIFFLAGS, &ifr);
	}

	close(fd);
}

static pid_t spawn_hostapd(void)
{
	pid_t pid = fork();
	if (pid != 0)
		return pid;

	/* Reset parent handlers; hostapd installs its own in eloop. */
	signal(SIGINT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);
	signal(SIGQUIT, SIG_DFL);

	{
		char *argv[] = { "xkb-ap-hostapd", "builtin", NULL };
		int rc = hostapd_main(2, argv);
		_exit(rc == 0 ? 0 : 1);
	}
}

static pid_t spawn_dnsmasq(void)
{
	pid_t pid = fork();
	if (pid != 0)
		return pid;

	signal(SIGINT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);
	signal(SIGQUIT, SIG_DFL);

	{
		char *argv[] = { "xkb-ap-dnsmasq", NULL };
		int rc = dnsmasq_main(1, argv);
		_exit(rc == 0 ? 0 : 1);
	}
}

static long long monotonic_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void wait_or_kill(pid_t hpid, int h_alive, pid_t dpid, int d_alive,
			 int grace_ms)
{
	long long deadline = monotonic_ms() + grace_ms;
	int st;

	while (h_alive || d_alive) {
		pid_t p = waitpid(-1, &st, WNOHANG);
		if (p > 0) {
			if (p == hpid)
				h_alive = 0;
			else if (p == dpid)
				d_alive = 0;
			continue;
		}
		if (p < 0) {
			if (errno == EINTR)
				continue;
			if (errno == ECHILD)
				break;
		}
		if (monotonic_ms() >= deadline) {
			fprintf(stderr, "xkb-ap: children stuck, sending SIGKILL\n");
			if (h_alive)
				kill(hpid, SIGKILL);
			if (d_alive)
				kill(dpid, SIGKILL);
			while (waitpid(-1, &st, 0) > 0 || errno == EINTR)
				;
			break;
		}
		{
			struct timespec ts = { 0, 100 * 1000 * 1000 };
			nanosleep(&ts, NULL);
		}
	}
}

static int mkdir_p(const char *path)
{
	char tmp[256];
	size_t len = strlen(path);
	char *p;

	if (len == 0 || len >= sizeof(tmp)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(tmp, path, len + 1);
	if (tmp[len - 1] == '/')
		tmp[len - 1] = '\0';

	for (p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			if (mkdir(tmp, 0755) < 0 && errno != EEXIST)
				return -1;
			*p = '/';
		}
	}
	if (mkdir(tmp, 0755) < 0 && errno != EEXIST)
		return -1;
	return 0;
}


static int read_machine_id(char *buf, size_t len)
{
	static const char *paths[] = {
		"/etc/machine-id",
		"/var/lib/dbus/machine-id",
	};
	size_t i;

	for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		FILE *f = fopen(paths[i], "r");
		char *p;
		size_t n;

		if (!f)
			continue;
		if (!fgets(buf, len, f)) {
			fclose(f);
			continue;
		}
		fclose(f);
		p = buf;
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			p++;
		n = strlen(p);
		while (n > 0 && (p[n - 1] == '\r' || p[n - 1] == '\n' ||
				 p[n - 1] == ' ' || p[n - 1] == '\t'))
			p[--n] = '\0';
		if (n > 0) {
			memmove(buf, p, n + 1);
			return 0;
		}
	}
	return -1;
}

static void get_ap_ssid(char *out, size_t out_len)
{
	char mid[128];

	if (read_machine_id(mid, sizeof(mid)) == 0) {
		uint32_t h = 2166136261u;
		const unsigned char *p = (const unsigned char *)mid;

		for (; *p; p++) {
			h ^= *p;
			h *= 16777619u;
		}
		snprintf(out, out_len, "xkbconnect-%08x", (unsigned int) h);
	} else {
		snprintf(out, out_len, "xkbconnect-00000000");
	}
}

static void publish_ap_ssid(const char *ssid)
{
	FILE *f = fopen("/run/xkb-ap.ssid", "w");

	if (!f)
		return;
	fprintf(f, "%s\n", ssid);
	fclose(f);
}

int main(void)
{
	pid_t hpid, dpid;
	int h_alive, d_alive;
	int status, ret = 0;

	char ap_ssid[64];

	setvbuf(stderr, NULL, _IONBF, 0);
	mount_minimal_fs();
	get_ap_ssid(ap_ssid, sizeof(ap_ssid));
	setenv("XKB_AP_SSID", ap_ssid, 1);
	publish_ap_ssid(ap_ssid);
	install_stop_handlers();

	if (net_setup() < 0)
		return 1;

	hpid = spawn_hostapd();
	if (hpid < 0) {
		perror("xkb-ap: fork hostapd");
		net_teardown();
		return 1;
	}
	dpid = spawn_dnsmasq();
	if (dpid < 0) {
		perror("xkb-ap: fork dnsmasq");
		kill(hpid, SIGTERM);
		wait_or_kill(hpid, 1, -1, 0, 5000);
		net_teardown();
		return 1;
	}
	h_alive = d_alive = 1;

	fprintf(stderr, "xkb-ap: AP up on %s (%s/%s, ssid=%s)\n",
		AP_IFACE, AP_ADDR, AP_MASK, ap_ssid);

	while (h_alive || d_alive) {
		pid_t p;

		if (stop_requested)
			break;

		p = waitpid(-1, &status, 0);
		if (p < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (p == hpid) {
			h_alive = 0;
			if (!stop_requested) {
				fprintf(stderr, "xkb-ap: hostapd exited unexpectedly\n");
				ret = 1;
				break;
			}
		} else if (p == dpid) {
			d_alive = 0;
			if (!stop_requested) {
				fprintf(stderr, "xkb-ap: dnsmasq exited unexpectedly\n");
				ret = 1;
				break;
			}
		}
	}

	if (h_alive)
		kill(hpid, SIGTERM);
	if (d_alive)
		kill(dpid, SIGTERM);
	wait_or_kill(hpid, h_alive, dpid, d_alive, 5000);
	net_teardown();

	fprintf(stderr, "xkb-ap: AP on %s closed\n", AP_IFACE);
	return ret;
}
