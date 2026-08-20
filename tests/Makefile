# Unit tests for vtserver. Requires only a C compiler; `make coverage'
# additionally requires gcov.

CC?=	cc
CFLAGS=	-g -Wall -std=gnu99 -I.
SRC=	test_vtserver.c
BIN=	test_vtserver

all: test

$(BIN): $(SRC) vttest.h ../vtserver/vtserver.c
	$(CC) $(CFLAGS) -o $(BIN) $(SRC)

test: $(BIN)
	./$(BIN)

# Line coverage of vtserver.c as exercised by the test suite
coverage: $(SRC) vttest.h ../vtserver/vtserver.c
	$(CC) $(CFLAGS) --coverage -c -o $(BIN)-cov.o $(SRC)
	$(CC) $(CFLAGS) --coverage -o $(BIN)-cov $(BIN)-cov.o
	./$(BIN)-cov
	gcov -r $(BIN)-cov.o

clean:
	rm -f $(BIN) $(BIN)-cov *.o *.gcno *.gcda *.gcov
