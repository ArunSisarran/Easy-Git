eg: src/main.cpp
	c++ -std=c++17 -O2 -Wall -Wextra -o eg src/main.cpp

test: eg
	./test.sh

install: eg
	mkdir -p ~/.local/bin && ln -sf "$(CURDIR)/eg" ~/.local/bin/eg

.PHONY: test install
