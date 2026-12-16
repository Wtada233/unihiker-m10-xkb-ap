# xkb-ap

Single self-contained static binary that reproduces the UNIHIKER soft-router
AP setup (hostapd + dnsmasq) with all defaults compiled into the program.

- Starting `xkb-ap` brings up the AP on `wlan0`: `10.1.1.1/24`, SSID
  `xkbconnect-0ebf11ff`, WPA2-PSK `xkbconnect`, channel 6, country CN,
  11n/WMM, DHCP `10.1.1.10-10.1.1.200/24` (gateway + DNS = `10.1.1.1`).
- Stopping `xkb-ap` (SIGINT/SIGTERM/SIGQUIT) stops hostapd and dnsmasq and
  tears the interface down (`SIOCSIFADDR 0.0.0.0`, link down).
- Needs no config files, no `/etc`, no `/usr/sbin/hostapd`, no unpacking.
  It can run as PID 1 on a disk that contains only this binary; when PID 1 it
  mounts `devtmpfs`/`proc`/`sysfs` on `/dev`, `/proc`, `/sys` itself.

## Fork layout

- `hostapd/` — forked hostapd 2.12.2
  - `hostapd/config_file.c`: built-in configuration (`hostapd_builtin_conf`)
    parsed with `fmemopen()`; the config file path is ignored.
  - `hostapd/hostapd/.config`: minimal build (nl80211 + internal crypto, no
    OpenSSL), static-friendly.
- `dnsmasq/` — forked dnsmasq 2.93
  - `src/option.c`: built-in configuration (`dnsmasq_builtin_conf`) parsed
    with `fmemopen()`; `no-daemon` keeps it in the foreground and skips
    pid-file/privilege-drop, `leasefile-ro` avoids lease files, and the
    default `user` lookup is disabled so no `/etc/passwd` is needed.
- `third_party/libnl/` — libnl 3.11.0 (built static, only `-lnl-3` and
  `-lnl-genl-3` are linked).
- `src/xkb-ap.c` — PID1/supervisor wrapper: sets the IP via ioctls, forks
  hostapd and dnsmasq from the same binary (their `main` symbols are renamed
  with `objcopy`), supervises them, handles shutdown.
- `tools/musl-gcc`, `tools/musl-gcc.specs` — static x86_64 musl toolchain
  using the musl headers and `libc.a` from `/mnt/sda3/usr/lib/musl`.

## Build

```sh
./tools/build.sh        # or: make
```

Produces `build/xkb-ap` (ELF 64-bit, statically linked, ~1.6 MB), linked
with `CGO_ENABLED`-free plain C against musl `libc.a`.

## Built-in default configuration

hostapd:

```
interface=wlan0
driver=nl80211
ssid=xkbconnect-0ebf11ff
hw_mode=g
channel=6
country_code=CN
ieee80211n=1
wmm_enabled=1
beacon_int=100
dtim_period=2
auth_algs=1
ignore_broadcast_ssid=0
wpa=2
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
wpa_passphrase=xkbconnect
```

dnsmasq:

```
interface=wlan0
bind-interfaces
dhcp-range=10.1.1.10,10.1.1.200,255.255.255.0,12h
dhcp-option=3,10.1.1.1
dhcp-option=6,10.1.1.1
no-resolv
no-hosts
log-dhcp
no-daemon
leasefile-ro
```

(`ctrl_interface=/run/hostapd` from the board config is intentionally omitted
so no `/run` directory is required.)
