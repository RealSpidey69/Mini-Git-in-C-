CXX ?= g++
CXXFLAGS ?= -O2
FLAGS = -std=c++17 -Wall -Wextra -Wpedantic

build/minigit: src/main.cpp src/repository.hpp
	mkdir -p build
	$(CXX) $(FLAGS) $(CXXFLAGS) src/main.cpp -lcrypto -o $@

test: build/minigit
	python3 tests/commands.py

.PHONY: test
