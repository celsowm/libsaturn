# Lion's stage music as CD audio (track 2), when prepare_music.py has rendered it
# from a local decomp. Without the file the disc is data only and the demo is silent.
EXAMPLE_CDDA_INPUT := $(wildcard examples/$(EXAMPLE)/generated/lion.wav)

# The two fighters, loaded into Low Work RAM at boot (prepare.py writes them).
EXAMPLE_ISO_DIR := examples/$(EXAMPLE)/generated/disc
EXAMPLE_ISO_FILES := $(EXAMPLE_ISO_DIR)/P1.BIN $(EXAMPLE_ISO_DIR)/P2.BIN
