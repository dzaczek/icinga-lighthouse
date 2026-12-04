all: esp32-sim

esp32-sim: main.cpp MockESP.h trelaylaatern.ino
	g++ -D LINUX_SIM -I. -O2 -pthread -o esp32-sim main.cpp -lcurl

# Host unit tests. Locally (outside Docker) pass the header dirs, e.g.
#   make test EXTRA_INC="-I../.. -I<ArduinoJson/src> -I<dir of httplib.h>"
CXX ?= g++
test: tests.cpp MockESP.h
	$(CXX) -std=c++17 -D LINUX_SIM -I. $(EXTRA_INC) -pthread -o unit-tests tests.cpp -lcurl && ./unit-tests

clean:
	rm -f esp32-sim unit-tests
