# Makefile for JC-APEX Host-side Protocol Tests
CXX ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra -Werror -std=c++17

all: test

test: test_protocol
	./test_protocol

test_protocol: test_protocol.cpp ../common/jcapex_protocol.h
	$(CXX) $(CXXFLAGS) test_protocol.cpp -o test_protocol

clean:
	rm -f test_protocol test_protocol.exe *.o *.obj

