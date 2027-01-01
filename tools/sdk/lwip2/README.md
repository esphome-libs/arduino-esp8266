```make install```: download, compile, install lwip2

```make latestmaster```: download latest lwip2, compile, install

```make latestupstream```: download latest lwip2 and latest upstream lwIP, compile, install

```make tcp_out```: download, compile, replace only tcp_out.o in the committed libraries

```make download```: download lwIP-2 builder

```make clean```: clean builder only

glue and lwIP debug options are in builder/glue/gluedebug.h

MSS values are in builder/Makefile.arduino

MSS values in boards.txt are only informative

The patch of this fork is in patches/; the Makefile applies it to lwIP for the build and removes it afterwards. It is made for lwIP 2.1.3: when `make latestmaster` or `make latestupstream` stops because it does not apply, refresh it, or remove it if lwIP has the change

The command `make` must be GNU make 4 or newer, as the builder calls it by that name: a build from scratch with make 3.81 (macOS) can silently leave objects out of a library

`tcp-write-exact-pbuf.patch` is espressif/esp-lwip#104. Only `tcp_out.o` of the libraries was rebuilt for it (`make tcp_out`, GCC 10.3.0), the other objects are those of core 3.1.2. `make install` rebuilds every object, which changes the code of most of them: do not commit its libraries without testing the whole stack on boards
