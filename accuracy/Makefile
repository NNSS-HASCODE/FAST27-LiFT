CXX ?= g++
CXXFLAGS ?= -O3 -std=c++17 -Wall -Wextra

.PHONY: all clean
all: lfs_simulator

lfs_simulator: lfs_simulator.cc lift_time.h
	$(CXX) $(CXXFLAGS) -fno-exceptions -o $@ $<

clean:
	$(RM) lfs_simulator
