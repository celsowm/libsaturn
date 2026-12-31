# The optional comparison uses an external source tree only for this example.
ifneq ($(strip $(YAUL_SOURCE)),)
YAUL_LIB := $(abspath $(YAUL_SOURCE))/libyaul
EXAMPLE_INCFLAGS += -DMATH_BENCH_YAUL -isystem $(YAUL_LIB)/libc/libc \
    -isystem $(YAUL_LIB)/gamemath -isystem $(YAUL_LIB)/scu/bus/cpu -isystem $(YAUL_LIB)/scu
vpath fix16%.c $(YAUL_LIB)/gamemath/fix16
EXAMPLE_EXTRA_SRCS += fix16.c fix16_sqrt.c fix16_vec3.c fix16_trig.c fix16_mat33.c fix16_mat43.c
endif
