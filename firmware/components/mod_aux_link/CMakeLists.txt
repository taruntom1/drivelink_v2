# mod_aux_link: the link.aux node. The engine and the instance are pure and
# also build natively (firmware/test/native), with src/native/ for the NRST
# seam; the device's NRST seam is src/idf/.
idf_component_register(SRCS "src/engine.cpp" "src/module.cpp" "src/idf/reset_line_idf.cpp"
    INCLUDE_DIRS "include" REQUIRES core core_os protocol mod_bus
    PRIV_REQUIRES esp_driver_gpio log)
