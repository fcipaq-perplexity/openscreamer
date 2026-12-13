# OpenScreamer's own sources (port/src), built as they are for the ESP32-P4 with
# OS_ESP32 defined, over the SDL2 stand-in (components/sdl_esp).
#
# The port puts its statics back to their first values between the parts of the
# program (menu, race, ...: port.c os_state_save / os_state_restore). Here that must
# cover the port's own statics and nothing else: linker.lf places this library's
# .data and .bss together and names their ends (_os_data_start/_end, _os_bss_*).
# For that every static must be in .data / .bss: no small-data sections, no
# common symbols.
set(OS_SRC "${CMAKE_CURRENT_LIST_DIR}/../../../port/src")

idf_component_register(
    SRCS "${OS_SRC}/main.c"
         "${OS_SRC}/mesh.c"
         "${OS_SRC}/unr.c"
         "${OS_SRC}/scene.c"
         "${OS_SRC}/drive.c"
         "${OS_SRC}/sound.c"
         "${OS_SRC}/cdaudio.c"
         "${OS_SRC}/third_party/decoders.c"
         "${OS_SRC}/music.c"
         "${OS_SRC}/fmchip.c"
         "${OS_SRC}/nuked/opl3_blocks.c"
         "${OS_SRC}/port.c"
         "${OS_SRC}/controls.c"
         "${OS_SRC}/s2_hooks.c"
    PRIV_INCLUDE_DIRS "${OS_SRC}" "${CMAKE_CURRENT_BINARY_DIR}"
    REQUIRES sdl_esp
    PRIV_REQUIRES vfs heap
    LDFRAGMENTS "linker.lf"
)

# the version (../VERSION + commits since, tools/version.sh), as the PC build has it
add_custom_target(os_version
    COMMAND ${CMAKE_COMMAND} -DSRC=${OS_SRC}/.. -DOUT=${CMAKE_CURRENT_BINARY_DIR}/os_version.h
            -P ${OS_SRC}/../version.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/os_version.h)
add_dependencies(${COMPONENT_LIB} os_version)

# C11, as the PC build (IDF builds C23, where Screamer 2's own "bool" is a keyword)
target_compile_definitions(${COMPONENT_LIB} PRIVATE OS_ESP32=1 S2_CONVERTED)
target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu11 -msmall-data-limit=0 -fno-common -fno-math-errno
    -Wno-error -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers
    -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable
    -Wno-format-truncation -Wno-format-overflow -Wno-stringop-truncation
    -Wno-implicit-fallthrough -Wno-maybe-uninitialized)
# the program's main() is called by the firmware's game thread
set_source_files_properties("${OS_SRC}/main.c" PROPERTIES COMPILE_DEFINITIONS "main=openscreamer_main")
# others' code, taken as it is (as the PC build has it)
set_source_files_properties("${OS_SRC}/third_party/decoders.c" PROPERTIES COMPILE_OPTIONS "-w")
# Screamer 2's routines read the game's words both as floats and as whole numbers
set_source_files_properties("${OS_SRC}/s2_hooks.c" PROPERTIES COMPILE_OPTIONS "-fno-strict-aliasing")
