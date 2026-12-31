
LWIP_PATCH = $(CURDIR)/patches/tcp-write-exact-pbuf.patch
PATCHED = builder/lwip2-src/src/core/tcp_out.c

# all and install patch the same file
.NOTPARALLEL:

# The patch is in the lwIP source only during the build: a source that is already there gets it too, and a later
# build of another branch does not. The object goes too, as make can miss a change made within the same second.
all install: builder/lwip2-src/README
	make -C builder -f Makefile.arduino upstream
	make -C builder/lwip2-src/src -f ../../makefiles/Makefile.patches
	cp $(PATCHED) $(PATCHED).unpatched
	trap 'mv $(PATCHED).unpatched $(PATCHED); rm -f builder/build-*/core/tcp_out.o' EXIT; \
	trap 'exit 1' INT TERM; \
	patch -N -p1 -d builder/lwip2-src < $(LWIP_PATCH) && make -C builder -f Makefile.arduino $@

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
