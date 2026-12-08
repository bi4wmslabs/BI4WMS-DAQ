idf_component_register(
    SRCS
        "main.cpp"
        "core/oasis_core.cpp"
        "core/oasis_scpi.cpp"
    INCLUDE_DIRS
        "."
        "core"
        "include"
)

target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)

if(NOT DEFINED OASIS_HARDWARE_VARIANT)
    message(FATAL_ERROR "OASIS_HARDWARE_VARIANT is not set. Build with: idf.py -DOASIS_HARDWARE_VARIANT=ERIS build  (or UROS)")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE "OASIS_HW_${OASIS_HARDWARE_VARIANT}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE "OASIS_FIRMWARE_VERSION=\"${OASIS_FIRMWARE_VERSION}\"")
