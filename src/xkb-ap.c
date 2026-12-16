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
#define NM_UNMANAGED_CONF "/etc/NetworkManager/conf.d/99-unmanaged-wlan0.conf"

/*
 * Keep NetworkManager from touching wlan0 while we run hostapd on it.
 * br0/usb0/usb1 are included as well so this drop-in is safe even if it
 * replaces the distribution's own unmanaged-devices list.
 */
static const char nm_unmanaged_conf[] =
	"[keyfile]\n"
	"unmanaged-devices=interface-name:wlan0;interface-name:br0;"
	"interface-name:usb0;interface-name:usb1\n";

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

static void ensure_nm_unmanaged(void)
{
	int fd;
	size_t off, len;
	pid_t pid;
	int st;

	if (access(NM_UNMANAGED_CONF, F_OK) == 0)
		return;

	if (mkdir_p("/etc/NetworkManager/conf.d") < 0) {
		fprintf(stderr, "xkb-ap: mkdir NetworkManager conf.d: %s\n",
			strerror(errno));
		return;
	}
	fd = open(NM_UNMANAGED_CONF, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (fd < 0) {
		if (errno != EEXIST)
			fprintf(stderr, "xkb-ap: create %s: %s\n",
				NM_UNMANAGED_CONF, strerror(errno));
		return;
	}
	len = sizeof(nm_unmanaged_conf) - 1;
	for (off = 0; off < len; ) {
		ssize_t n = write(fd, nm_unmanaged_conf + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "xkb-ap: write %s: %s\n",
				NM_UNMANAGED_CONF, strerror(errno));
			close(fd);
			return;
		}
		off += (size_t) n;
	}
	close(fd);
	fprintf(stderr, "xkb-ap: created %s\n", NM_UNMANAGED_CONF);

	/* Best effort: apply immediately if NetworkManager is already running. */
	pid = fork();
	if (pid == 0) {
		int nul = open("/dev/null", O_RDWR);
		if (nul >= 0) {
			dup2(nul, STDIN_FILENO);
			dup2(nul, STDOUT_FILENO);
			dup2(nul, STDERR_FILENO);
			if (nul > STDERR_FILENO)
				close(nul);
		}
		execlp("systemctl", "systemctl", "reload", "NetworkManager",
		       (char *) NULL);
		execlp("nmcli", "nmcli", "general", "reload", (char *) NULL);
		_exit(127);
	}
	if (pid > 0)
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
}

int main(void)
{
	pid_t hpid, dpid;
	int h_alive, d_alive;
	int status, ret = 0;

	setvbuf(stderr, NULL, _IONBF, 0);
	mount_minimal_fs();
	ensure_nm_unmanaged();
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

	fprintf(stderr, "xkb-ap: AP up on %s (%s/%s, ssid=xkbconnect-0ebf11ff)\n",
		AP_IFACE, AP_ADDR, AP_MASK);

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
