idf_component_register(SRCS "main.c" "board.c" "gfx.c" "game.c" "audio.c"
                       INCLUDE_DIRS "."
                       EMBED_FILES "../splash.wav" "../horn.wav" "../321row.wav")

# ---- Sprites: art/*.png -> generated sprites.c/.h on every build ----
# Format: file.png:scale[:name=x][:recolor=FROM>TO]. The art is drawn at 3x; scale
# shrinks it cleanly. The AI kayak is the player art with its reds turned blue.
set(SPRITE_SPECS
    "kayak_player.png:0.4"
    "kayak_player_0.png:0.4"
    "kayak_player_1.png:0.4"
    "kayak_player.png:0.4:name=kayak_cpu:recolor=0>215"
    "kayak_player_0.png:0.4:name=kayak_cpu_0:recolor=0>215"
    "kayak_player_1.png:0.4:name=kayak_cpu_1:recolor=0>215"
    "paddle.png:0.4"
    "cpu_arrow.png:0.5"
)
set(ART_DIR "${CMAKE_CURRENT_LIST_DIR}/../art")
set(SPRITE_TOOL "${CMAKE_CURRENT_LIST_DIR}/../tools/png2sprite.py")
set(SPRITE_PNGS "")
foreach(spec ${SPRITE_SPECS})
    string(REGEX REPLACE ":.*$" "" png "${spec}")
    list(APPEND SPRITE_PNGS "${ART_DIR}/${png}")
endforeach()
set(GEN_C "${CMAKE_CURRENT_BINARY_DIR}/sprites.c")
set(GEN_H "${CMAKE_CURRENT_BINARY_DIR}/sprites.h")
idf_build_get_property(python PYTHON)
add_custom_command(
    OUTPUT "${GEN_C}" "${GEN_H}"
    COMMAND "${python}" "${SPRITE_TOOL}" --art "${ART_DIR}" --out-c "${GEN_C}" --out-h "${GEN_H}" ${SPRITE_SPECS}
    DEPENDS ${SPRITE_PNGS} "${SPRITE_TOOL}"
    COMMENT "Converting art/*.png to sprites"
    VERBATIM)
target_sources(${COMPONENT_LIB} PRIVATE "${GEN_C}" "${GEN_H}")
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
