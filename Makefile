# make                  builds the player, n64/atomic64genesis.z64
# make GAME=game.md     also puts the game behind it: genesis.z64
# N64_INST is the install folder of the Reality Development Kit toolchain.
ifndef N64_INST
$(error Set N64_INST to the install folder of the Reality Development Kit, see README.md)
endif
all: player $(if $(GAME),genesis.z64)
player:
	$(MAKE) -C n64 -j4
ifdef GAME
genesis.z64: player $(GAME) tools/mkrom.py
	python3 tools/mkrom.py n64/atomic64genesis.z64 $(GAME) $@
else
	@echo "The player is n64/atomic64genesis.z64. It needs a game: make GAME=game.md"
endif
clean:
	rm -rf n64/build n64/*.z64 n64/order.ld n64/placed.ld genesis.z64
.PHONY: all player clean
