.PHONY: all docker clean

all:
	./tools/build.sh

docker:
	./tools/docker-build.sh

clean:
	rm -rf build
