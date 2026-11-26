# Mini language compiler
#   make                          build ./minic and build/rt.o
#   make test                     run the test-suite
#   make install                  install the `mini` command into ~/.local (no sudo)
#   sudo make install PREFIX=/usr/local
#   make install BIN_NAME=glmini  install under another command name
#   make uninstall
#   make clean
CC      ?= cc
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter
BISON   ?= bison
FLEX    ?= flex

# Use the Boehm garbage collector (libgc) when it is installed.
HAVE_GC := $(shell printf '\#include <gc.h>\n' | $(CC) -E -x c - >/dev/null 2>&1 && echo yes)
ifeq ($(HAVE_GC),yes)
  RT_DEFS = -DUSE_GC
  GC_LIBS = -lgc
else
  RT_DEFS =
  GC_LIBS =
endif

SRC = src/ast.c src/diag.c src/semantic.c src/codegen.c src/main.c

all: minic build/rt.o build/config.sh

build:
	mkdir -p build

build/mini.tab.c build/mini.tab.h: src/mini.y | build
	$(BISON) -d -o build/mini.tab.c src/mini.y

build/lex.yy.c: src/mini.l build/mini.tab.h | build
	$(FLEX) -o build/lex.yy.c src/mini.l

minic: $(SRC) build/mini.tab.c build/lex.yy.c src/*.h
	$(CC) $(CFLAGS) -Isrc -Ibuild -o $@ $(SRC) build/mini.tab.c build/lex.yy.c

build/rt.o: runtime/rt.c | build
	$(CC) -O2 -g -Wall -Wextra $(RT_DEFS) -c runtime/rt.c -o $@

build/config.sh: | build
	@printf 'GC_LIBS="%s"\n' "$(GC_LIBS)" > $@

test: all
	./tests/run_tests.sh

PREFIX   ?= $(HOME)/.local
BIN_NAME ?= mini
LIBDIR    = $(PREFIX)/lib/mini

install: all
	mkdir -p $(LIBDIR)/build $(PREFIX)/bin
	install -m 755 mini minic $(LIBDIR)/
	install -m 644 build/rt.o build/config.sh $(LIBDIR)/build/
	ln -sf $(LIBDIR)/mini $(PREFIX)/bin/$(BIN_NAME)
	@echo
	@echo "Installed: $(PREFIX)/bin/$(BIN_NAME)"
	@case ":$$PATH:" in *":$(PREFIX)/bin:"*) ;; \
	  *) echo "NOTE: $(PREFIX)/bin is not on your PATH. Add this line to ~/.bashrc:"; \
	     echo '  export PATH="$(PREFIX)/bin:$$PATH"' ;; esac

uninstall:
	rm -rf $(LIBDIR)
	rm -f $(PREFIX)/bin/$(BIN_NAME)

clean:
	rm -rf build minic

.PHONY: all test install uninstall clean
