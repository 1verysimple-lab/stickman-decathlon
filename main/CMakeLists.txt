idf_component_register(SRCS "capture.c" "music.c" "trophies.c" "daily.c" "ghost.c" "online.c" "sha256.c" "rewind.c" "countries.c" "players.c" "ev_swim.c" "ev_diving.c" "replay.c" "ev_archery.c" "ev_discus.c" "ev_hammer.c" "ev_cycle.c" "ev_shotput.c" "ev_javelin.c" "arena.c" "app.c" "ev_dash.c" "scores.c" "events.c" "stickman.c" "motion.c" "main.c" "board.c" "gfx.c" "game.c" "audio.c" "storage.c" "net.c"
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

# ---- Anthems: anthems/*.mid -> generated anthems.c/.h (chiptune melody + bass) ----
# MIDIs: "National anthems of the world" by Maicarons, CC BY 4.0 (see anthems/README.md).
# Order doesn't matter; countries.c looks them up by code.
set(ANTHEM_CODES us gb de fr it es se no dk fi is nl be pl pt ie at hu ee ua gr tr jp kr cn in br ar ca mx au)
set(ANTHEM_DIR "${CMAKE_CURRENT_LIST_DIR}/../anthems")
set(ANTHEM_TOOL "${CMAKE_CURRENT_LIST_DIR}/../tools/midi2tune.py")
set(ANTHEM_MIDS "")
foreach(code ${ANTHEM_CODES})
    list(APPEND ANTHEM_MIDS "${ANTHEM_DIR}/${code}.mid")
endforeach()
set(ANTHEM_C "${CMAKE_CURRENT_BINARY_DIR}/anthems.c")
set(ANTHEM_H "${CMAKE_CURRENT_BINARY_DIR}/anthems.h")
add_custom_command(
    OUTPUT "${ANTHEM_C}" "${ANTHEM_H}"
    COMMAND "${python}" "${ANTHEM_TOOL}" --dir "${ANTHEM_DIR}" --out-c "${ANTHEM_C}" --out-h "${ANTHEM_H}" ${ANTHEM_CODES}
    DEPENDS ${ANTHEM_MIDS} "${ANTHEM_TOOL}"
    COMMENT "Converting anthems/*.mid to chiptune tables"
    VERBATIM)
target_sources(${COMPONENT_LIB} PRIVATE "${ANTHEM_C}" "${ANTHEM_H}")

# ---- Online leaderboard server URL: server/api_url.txt (one line), written after deploying ----
set(API_FILE "${CMAKE_CURRENT_LIST_DIR}/../server/api_url.txt")
if(EXISTS "${API_FILE}")
    file(READ "${API_FILE}" ONLINE_API_URL)
    string(STRIP "${ONLINE_API_URL}" ONLINE_API_URL)
    set_source_files_properties(online.c PROPERTIES COMPILE_DEFINITIONS "ONLINE_API=\"${ONLINE_API_URL}\"")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${API_FILE}")
endif()
