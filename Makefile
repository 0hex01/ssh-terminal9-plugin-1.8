VERSION := 1.8
PKG_CONFIG := pkg-config
GTK_VTE_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk+-3.0 vte-2.91 gmodule-2.0)
GTK_VTE_LIBS := $(shell $(PKG_CONFIG) --libs gtk+-3.0 vte-2.91 gmodule-2.0)
CXXFLAGS ?= -O2 -Wall -Wextra -std=c++17 -fPIC

.PHONY: all install deb clean
all: ssh-terminal.so ssh-terminal-app

ssh-terminal.so: ssh-terminal-plugin.cpp terminal9-native-plugin.h Makefile terminal9-window-controls.h
	$(CXX) $(CXXFLAGS) $(GTK_VTE_CFLAGS) -shared \
	-o $@ $< $(GTK_VTE_LIBS)

ssh-terminal-app: ssh-terminal-plugin.cpp terminal9-native-plugin.h Makefile terminal9-window-controls.h
	$(CXX) $(CXXFLAGS) $(GTK_VTE_CFLAGS) -DSSH_TERMINAL_STANDALONE \
	-o $@ $< $(GTK_VTE_LIBS)

PREFIX ?= /usr/local

install: ssh-terminal-app
	install -Dm755 ssh-terminal-app \
	    "$(DESTDIR)$(PREFIX)/bin/ssh-terminal"
	install -Dm755 sshterm "$(DESTDIR)$(PREFIX)/bin/sshterm"

# Standalone .deb: /usr/bin/ssh-terminal on the system path.
DEB_NAME := ssh-terminal_$(VERSION)_amd64
PKG_DIR  := pkg/$(DEB_NAME)

deb: ssh-terminal-app
	rm -rf $(PKG_DIR)
	install -d $(PKG_DIR)/DEBIAN \
	    $(PKG_DIR)/usr/bin \
	    $(PKG_DIR)/usr/share/doc/ssh-terminal
	install -Dm755 ssh-terminal-app \
	    $(PKG_DIR)/usr/bin/ssh-terminal
	install -Dm755 sshterm $(PKG_DIR)/usr/bin/sshterm
	install -Dm644 README.md \
	    $(PKG_DIR)/usr/share/doc/ssh-terminal/README.md
	install -Dm644 LICENSE.md \
	    $(PKG_DIR)/usr/share/doc/ssh-terminal/copyright
	printf 'Package: ssh-terminal\nVersion: $(VERSION)\nArchitecture: amd64\nMaintainer: 0hex01 (Michael McClure)\nDepends: libgtk-3-0t64 | libgtk-3-0, libvte-2.91-0, openssh-client, inetutils-telnet | telnet-client\nRecommends: netcat-openbsd, socat\nDescription: PuTTY-style multi-protocol terminal for Terminal9\n Standalone app plus the Terminal9 native plugin.\n' \
	    > $(PKG_DIR)/DEBIAN/control
	dpkg-deb --root-owner-group --build $(PKG_DIR) $(DEB_NAME).deb

clean:
	rm -f ssh-terminal.so ssh-terminal-app
	rm -rf pkg
