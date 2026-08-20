vtserver
========

Copy PDP-11 disk/tape images to physical media and back

About
-----

vtserver was written by Warren Toomey (wkt@cs.adfa.edu.au). This repository starts with Version 2.3, released March 2001.

Building
--------

Requirements:

* POSIX build environment
* sane `make` (GNU Make, BSD Make, et c.)
* sane C compiler (tests with GCC)

To build the server portion of vtserver, change to the vtserver directory and run `make`. Edit `.vtrc` for your system's serial port and the disk images you want to use. Follow `vtreadme.txt` for additional instructions.

Testing
-------

The `tests` directory holds unit tests for the server's tape protocol
(`vtserver/vtserver.c`). They need nothing beyond a C compiler:

    cd tests && make test

Set `VT_TEST_VERBOSE=1` to see the server's own stderr chatter while the tests
run. With gcov installed, `make coverage` reports line coverage of
`vtserver.c`; note that the tests which drive `server_loop()` do so in a child
process that is killed, so their coverage is not counted.

The standalone PDP-11 utilities under `pdpvtstand` are cross-compiled for the
PDP-11 and are not covered by these tests.
