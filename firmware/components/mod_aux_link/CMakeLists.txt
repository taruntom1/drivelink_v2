# mod_aux_link: the link.aux node and the aux raw-I/O types. The engine, the
# instance, the aux backends and types are pure and also build natively
# (firmware/test/native, host/vdev), with src/native/ for the NRST seam; the
# device's NRST seam is src/idf/.
idf_component_register(SRCS "src/engine.cpp" "src/module.cpp" "src/backends.cpp" "src/aux_types.cpp" "src/aux_controller.cpp"
                            "src/idf/reset_line_idf.cpp"
    INCLUDE_DIRS "include" REQUIRES core core_os protocol mod_bus mod_motor mod_servo
    PRIV_REQUIRES esp_driver_gpio log)
