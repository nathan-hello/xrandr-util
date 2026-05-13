CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
BIN_LOCAL ?= ./bin/xrandr-util
BIN_INSTALL ?= /usr/local/bin/xrandr-util
DIR_SV ?= /etc/sv/xrandr-util
DIR_VS ?= /var/service/xrandr-util

all:
	mkdir -p ./bin
	$(CC) $(CFLAGS) -o $(BIN_LOCAL) main.c -lX11 -lXrandr

install: all
	cp $(BIN_LOCAL) $(BIN_INSTALL)
	chmod 755 $(BIN_INSTALL)
	cp -R sv $(DIR_SV)
	ln -s $(DIR_SV) $(DIR_VS)

clean:
	rm $(BIN_LOCAL)
	rm $(BIN_INSTALL)
	rmdir ./bin
	rm -r $(DIR_SV)
	unlink $(DIR_VS)
