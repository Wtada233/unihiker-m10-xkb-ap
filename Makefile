.PHONY: all clean

all:
	./tools/build.sh

clean:
	rm -rf build hostapd/build hostapd/hostapd/hostapd
	$(MAKE) -C dnsmasq clean || true
