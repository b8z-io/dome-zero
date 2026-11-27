# Builds Dome Zero for the CardputerZero (on the device, or in CI for arm64), or for a desktop to test headless.
CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-parameter
# OpenMP spreads the view's projection over the four cores; kept apart from CFLAGS so overriding those keeps it.
OMP = -fopenmp
LDLIBS = -lasound -lm -lpthread
SRC = src/main.c src/video.c src/imu.c src/device.c src/font.c src/capture.c

dome-zero: $(SRC) src/*.h
	$(CC) $(CFLAGS) $(OMP) -o $@ $(SRC) $(LDLIBS) $(OMP)

clean:
	rm -f dome-zero

.PHONY: clean
