# mod_aux_link: the link.aux node. The engine (src/engine.cpp) is pure and
# also builds natively (firmware/test/native).
idf_component_register(SRCS "src/engine.cpp"
    INCLUDE_DIRS "include" REQUIRES core core_os protocol mod_bus)
