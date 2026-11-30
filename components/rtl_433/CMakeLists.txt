# A subset of rtl_433 (https://github.com/merbanan/rtl_433, GPL-2.0-or-later,
# see COPYING) at 6ef3587874323da3ff3c487f137f43cd6d4a7a61: the pulse
# slicers, bit buffer, data and a set of OOK decoders, unmodified.
# rtl_433_lite.c is Bruce's: the decoder list and run_ook_demods().
# core/rf feeds it the bursts it receives.
file(GLOB RTL_433_DEVICES "${CMAKE_CURRENT_LIST_DIR}/src/devices/*.c")
idf_component_register(SRCS "src/abuf.c"
                            "src/bit_util.c"
                            "src/bitbuffer.c"
                            "src/data.c"
                            "src/decoder_util.c"
                            "src/logger.c"
                            "src/pulse_slicer.c"
                            "src/rtl_433_lite.c"
                            ${RTL_433_DEVICES}
                       INCLUDE_DIRS "include")
# 25 rows of 40 bytes: bit buffers live on the decoding task's stack.
target_compile_definitions(${COMPONENT_LIB} PUBLIC RTL_433_REDUCE_STACK_USE)
# Upstream prints uint32_t with %X, which is long on Xtensa.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format)
