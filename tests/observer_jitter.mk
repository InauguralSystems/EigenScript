# Link to the suite's runtime objects without changing the executable alias.
include Makefile

JITTER_VARIANT ?= release
jitter_objects := $(filter-out build/$(JITTER_VARIANT)/main.o,$(OBJ_$(JITTER_VARIANT)))
.PHONY: observer-jitter
observer-jitter: $(jitter_objects) tests/test_observer_jitter.c
	$(CC) $(FLAGS_$(JITTER_VARIANT)) -Isrc -o build/$(JITTER_VARIANT)/test_observer_jitter \
		tests/test_observer_jitter.c $(jitter_objects) $(LIBS_$(JITTER_VARIANT))
