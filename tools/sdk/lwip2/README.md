```make install```: download, compile, install lwip2

```make latestmaster```: download latest lwip2, compile, install

```make latestupstream```: download latest lwip2 and latest upstream lwIP, compile, install

```make download```: download lwIP-2 builder

```make clean```: clean builder only

glue and lwIP debug options are in builder/glue/gluedebug.h

MSS values are in builder/Makefile.arduino

MSS values in boards.txt are only informative

Patches of this fork are in patches/; the Makefile copies them into the builder, which applies them to lwIP

`tcp-write-exact-pbuf.patch` is espressif/esp-lwip#104. Only `tcp_out.o` of the libraries was rebuilt for it (GCC 10.3.0), the other objects are those of core 3.1.2
