# The optional comparison uses an external source tree only for this example.
ifneq ($(strip $(MATH_BENCH_DIVISOR)),)
EXAMPLE_INCFLAGS += -DMATH_BENCH_DIVISOR=$(MATH_BENCH_DIVISOR)
endif

ifneq ($(strip $(YAUL_SOURCE)),)
ifneq ($(strip $(JO_SOURCE)),)
$(error Choose either YAUL_SOURCE or JO_SOURCE)
endif
YAUL_LIB := $(abspath $(YAUL_SOURCE))/libyaul
EXAMPLE_INCFLAGS += -DMATH_BENCH_YAUL -isystem $(YAUL_LIB)/libc/libc \
    -isystem $(YAUL_LIB)/gamemath -isystem $(YAUL_LIB)/scu/bus/cpu -isystem $(YAUL_LIB)/scu
vpath fix16%.c $(YAUL_LIB)/gamemath/fix16
EXAMPLE_EXTRA_SRCS += fix16.c fix16_sqrt.c fix16_vec3.c fix16_trig.c fix16_mat33.c fix16_mat43.c
else ifneq ($(strip $(JO_SOURCE)),)
JO_LIB := $(abspath $(JO_SOURCE))/jo_engine
EXAMPLE_INCFLAGS += -DMATH_BENCH_JO -DJO_FRAMERATE=60 -fms-extensions -isystem $(JO_LIB)
ifeq ($(JO_MAT4),1)
EXAMPLE_INCFLAGS += -DMATH_BENCH_JO_MAT4
endif
vpath math.c $(JO_LIB)
vpath tools.c $(JO_LIB)
EXAMPLE_EXTRA_SRCS += math.c tools.c
endif
