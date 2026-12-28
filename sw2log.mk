# Include this file from a homebrew Makefile, then add SW2LOG_CFLAGS to the
# compiler flags and SW2LOG_LIB (or SW2LOG_HOST_LIB for host tests) to the
# prerequisites and link inputs. See README.md for an example.
SW2LOG_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
SW2LOG_CFLAGS := -I$(SW2LOG_DIR)/include
SW2LOG_HEADERS := $(SW2LOG_DIR)/include/sw2log.h
SW2LOG_LIB := $(SW2LOG_DIR)/build/libsw2log.a
SW2LOG_HOST_LIB := $(SW2LOG_DIR)/build/host/libsw2log.a

# Ask the library's Makefile on every build whether an archive is stale. An
# unchanged archive keeps its timestamp, so it does not relink the homebrew.
.PHONY: sw2log-force
$(SW2LOG_LIB): sw2log-force
	@$(MAKE) --no-print-directory -s -C $(SW2LOG_DIR) build/libsw2log.a
$(SW2LOG_HOST_LIB): sw2log-force
	@$(MAKE) --no-print-directory -s -C $(SW2LOG_DIR) build/host/libsw2log.a
