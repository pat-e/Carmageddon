cmake_minimum_required(VERSION 3.20)
project(launcher_audio C)

# CMake verifies cached archives too, and only downloads missing or mismatched files.
set(cache_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../.vendor-cache")
file(MAKE_DIRECTORY "${cache_dir}")
function(xiph_source codec version sha256)
    set(name lib${codec}-${version})
    set(archive "${cache_dir}/${name}.tar.xz")
    file(DOWNLOAD "https://downloads.xiph.org/releases/${codec}/${name}.tar.xz"
         "${archive}" EXPECTED_HASH SHA256=${sha256} TLS_VERIFY ON)
    set(stamp "${CMAKE_CURRENT_BINARY_DIR}/${name}/.extracted-${sha256}")
    if(NOT EXISTS "${stamp}")
        file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
        file(TOUCH "${stamp}")
    endif()
    set(${codec} "${CMAKE_CURRENT_BINARY_DIR}/${name}" PARENT_SCOPE)
endfunction()

xiph_source(ogg 1.3.5 c4d91be36fc8e54deae7575241e03f4211eb102afb3fc0775fbbc1b740016705)
xiph_source(vorbis 1.3.7 b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b)

# Use the fixed-width types available on all launcher targets. Stage only
# public headers so the launcher never needs a system codec development kit.
set(include_dir "${CMAKE_CURRENT_BINARY_DIR}/include")
set(INCLUDE_INTTYPES_H 1)
set(INCLUDE_STDINT_H 1)
set(INCLUDE_SYS_TYPES_H 1)
foreach(bits 16 32 64)
    set(SIZE${bits} int${bits}_t)
    set(USIZE${bits} uint${bits}_t)
endforeach()
configure_file("${ogg}/include/ogg/config_types.h.in" "${include_dir}/ogg/config_types.h" @ONLY)
foreach(header ogg.h os_types.h)
    configure_file("${ogg}/include/ogg/${header}" "${include_dir}/ogg/${header}" COPYONLY)
endforeach()
foreach(header codec.h vorbisenc.h)
    configure_file("${vorbis}/include/vorbis/${header}" "${include_dir}/vorbis/${header}" COPYONLY)
endforeach()

# Combine libogg, libvorbis and libvorbisenc into one private static archive.
set(vorbis_sources mdct.c smallft.c block.c envelope.c window.c lsp.c lpc.c
    analysis.c synthesis.c psy.c info.c floor1.c floor0.c res0.c mapping0.c
    registry.c codebook.c sharedbook.c lookup.c bitrate.c vorbisenc.c)
list(TRANSFORM vorbis_sources PREPEND "${vorbis}/lib/")
add_library(xiph STATIC "${ogg}/src/bitwise.c" "${ogg}/src/framing.c" ${vorbis_sources})
target_include_directories(xiph PRIVATE "${include_dir}" "${vorbis}/lib")
set_target_properties(xiph PROPERTIES C_VISIBILITY_PRESET hidden)
