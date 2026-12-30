idf_component_register(
    SRCS "thermal_printer.c"
    INCLUDE_DIRS "." "../../../include" "../../../../src")

target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
