# SPDX-License-Identifier: MIT
# Keep the two WAV files as the only source of truth. Generate private,
# read-only arrays in the build tree, including for cross compilation.
set(xt_ring_dir "${CMAKE_CURRENT_BINARY_DIR}/embedded_rings")
set(xt_ring_data "#include <stdint.h>\n")
foreach(direction IN ITEMS outgoing incoming)
    set(wav "${CMAKE_CURRENT_LIST_DIR}/kids_watch_${direction}_tiny.wav")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wav}")
    file(READ "${wav}" data HEX)
    string(REGEX REPLACE "(..)" "0x\\1," data "${data}")
    string(APPEND xt_ring_data "static const uint8_t ring_${direction}[] = {${data}};\n")
endforeach()
file(CONFIGURE OUTPUT "${xt_ring_dir}/media_rings.h" CONTENT "${xt_ring_data}" @ONLY)
unset(xt_ring_data)
unset(data)
