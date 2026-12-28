# make test: builds and runs the tests that need no console and no game. Needs gcc and g++.
B = build/tests
CORE = $(B)/sound.o $(B)/fit.o $(B)/rsp.o $(B)/decode.o $(B)/psg.o
test: $(B)/song $(B)/burst $(B)/many $(B)/ring
	$(B)/song 20
	$(B)/burst
	$(B)/many
	$(B)/ring
$(B)/sound.o: sound.c
$(B)/fit.o: fit.c
$(B)/ring.o: ring.c
$(B)/rsp.o: rsp/rsp.c
$(B)/decode.o: model/decode.c
$(B)/psg.o: model/psg.c
$(CORE) $(B)/ring.o:
	@mkdir -p $(B)
	gcc -O2 -w -c -o $@ $<
$(B)/ring: tests/ring.cpp $(B)/ring.o
	g++ -O2 -w -std=c++17 -o $@ $^
$(B)/%: tests/%.cpp tests/run.h tests/song.h $(CORE) sim/rsp.cpp
	g++ -O2 -w -std=c++17 -o $@ $< sim/rsp.cpp $(CORE)
clean:
	rm -rf build
.PHONY: test clean
