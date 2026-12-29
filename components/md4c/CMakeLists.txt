idf_component_register(
    SRCS "md4c.c"
    INCLUDE_DIRS "."
)
target_compile_definitions(${COMPONENT_LIB} PUBLIC MD4C_USE_UTF8)
