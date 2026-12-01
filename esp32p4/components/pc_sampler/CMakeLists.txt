set(srcs "pc_sampler.c")
if(CONFIG_OS_PROFILER)
    list(APPEND srcs "memtrace.c")
endif()
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_hw_support freertos log heap
)
if(CONFIG_OS_PROFILER)
    # Route every memcpy/memmove through the caller tracer (memtrace.c).
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=memcpy" "-Wl,--wrap=memmove")
endif()
