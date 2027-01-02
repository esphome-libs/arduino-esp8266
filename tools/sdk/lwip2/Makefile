
LWIP_PATCH = $(CURDIR)/patches/tcp-write-exact-pbuf.patch
PATCHED = builder/lwip2-src/src/core/tcp_out.c

PREFIX ?= ../../xtensa-lx106-elf

# all and install patch the same file
.NOTPARALLEL:

# The patch is in the lwIP source only during the build: a source that is already there gets it too, and a later
# build of another branch does not. The object goes too, as make can miss a change made within the same second.
# A killed build can leave the patch in, so it is taken out first.
all install: builder/lwip2-src/README
	! patch -R -f -s --dry-run -p1 -d builder/lwip2-src < $(LWIP_PATCH) > /dev/null 2>&1 || \
	patch -R -f -p1 -d builder/lwip2-src < $(LWIP_PATCH)
	make -C builder -f Makefile.arduino upstream
	make -C builder/lwip2-src/src -f ../../makefiles/Makefile.patches
	cp $(PATCHED) $(PATCHED).unpatched
	trap 'mv $(PATCHED).unpatched $(PATCHED); rm -f builder/build-*/core/tcp_out.o' EXIT; \
	trap 'exit 1' HUP INT TERM; \
	patch -N -p1 -d builder/lwip2-src < $(LWIP_PATCH) && make -C builder -f Makefile.arduino $@

# Replaces only tcp_out.o in the committed libraries: all writes new ones, so those are taken back from git first
tcp_out: export BUILD_FLAGS = -fdebug-prefix-map=$(CURDIR)/= -fdebug-prefix-map=$(abspath $(PREFIX))=toolchain
tcp_out: clean all
	git checkout -- ../lib/liblwip2-*.a ../lib/liblwip6-*.a
	set -e; for lib in builder/liblwip*.a; do \
		$(abspath $(PREFIX))/bin/xtensa-lx106-elf-ar x $$lib tcp_out.o; \
		$(abspath $(PREFIX))/bin/xtensa-lx106-elf-ar r ../lib/$${lib#builder/} tcp_out.o; \
	done; rm tcp_out.o

clean: builder/lwip2-src/README
	make -C builder -f Makefile.arduino $@

latestmaster: downloadmaster install

latestupstream: downloadupstream install

downloadupstream: downloadmaster
	cd builder/lwip2-src; git checkout master

downloadmaster: download
	cd builder; git checkout master

download: builder/lwip2-src/README

builder/lwip2-src/README:
	git submodule update --init --recursive builder
