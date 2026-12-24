# Speex 1.2.1 (https://github.com/xiph/speex), what decoding needs: the
# game's Sims' voices are Speex. speex_config_types.h is written by hand, as
# its configure script would.
file(GLOB SPEEX_SOURCES CONFIGURE_DEPENDS libspeex/*.c)
add_library(genie_speex STATIC ${SPEEX_SOURCES})
target_include_directories(genie_speex SYSTEM PUBLIC include)
target_include_directories(genie_speex PRIVATE libspeex)
target_compile_definitions(genie_speex PRIVATE FLOATING_POINT USE_ALLOCA EXPORT=)
if(MSVC)
    target_compile_options(genie_speex PRIVATE /w)
else()
    target_compile_options(genie_speex PRIVATE -w)
endif()
