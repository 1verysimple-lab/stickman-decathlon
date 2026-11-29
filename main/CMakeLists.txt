idf_component_register(SRCS "ev_swim.c" "ev_skate.c" "ev_diving.c" "replay.c" "ev_archery.c" "ev_discus.c" "ev_cycle.c" "ev_shotput.c" "ev_javelin.c" "arena.c" "app.c" "ev_dash.c" "scores.c" "events.c" "stickman.c" "motion.c" "main.c" "board.c" "gfx.c" "game.c" "audio.c" "storage.c" "net.c"
                       INCLUDE_DIRS "."
                       EMBED_FILES "../splash.wav" "../horn.wav" "../321row.wav"
                       "../game_sounds/bang.wav" "../game_sounds/bell.wav" "../game_sounds/cheer.wav" "../game_sounds/clack.wav" "../game_sounds/fanfare.wav" "../game_sounds/ooh.wav" "../game_sounds/rumble.wav" "../game_sounds/scrape.wav" "../game_sounds/splash_big.wav" "../game_sounds/stroke.wav" "../game_sounds/thock.wav" "../game_sounds/thud.wav" "../game_sounds/whistle.wav" "../game_sounds/whoosh.wav")

# ---- Sprites: art/*.png -> generated sprites.c/.h on every build ----
# Format: file.png:scale[:name=x][:recolor=FROM>TO]. The art is drawn at 3x; scale
# shrinks it cleanly. Rival personalities & HUD dots reuse the same PNGs with hue shift.
set(SPRITE_SPECS
    "kayak_player.png:0.4"
    "kayak_player_0.png:0.4"
    "kayak_player_1.png:0.4"
    "kayak_player.png:0.4:name=kayak_cpu:recolor=0>215"
    "kayak_player_0.png:0.4:name=kayak_cpu_0:recolor=0>215"
    "kayak_player_1.png:0.4:name=kayak_cpu_1:recolor=0>215"
    "kayak_player.png:0.4:name=kayak_sprinter:recolor=0>135"
    "kayak_player_0.png:0.4:name=kayak_sprinter_0:recolor=0>135"
    "kayak_player_1.png:0.4:name=kayak_sprinter_1:recolor=0>135"
    "kayak_player.png:0.4:name=kayak_closer:recolor=0>285"
    "kayak_player_0.png:0.4:name=kayak_closer_0:recolor=0>285"
    "kayak_player_1.png:0.4:name=kayak_closer_1:recolor=0>285"
    "paddle.png:0.4"
    "cpu_arrow.png:0.5"
    "cpu_dot.png:0.5:name=dot_cpu"
    "cpu_dot.png:0.5:name=dot_me:recolor=210>48"
    "cpu_dot.png:0.5:name=dot_sprinter:recolor=210>135"
    "cpu_dot.png:0.5:name=dot_closer:recolor=210>285"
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
