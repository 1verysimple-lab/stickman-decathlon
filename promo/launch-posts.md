# Launch posts

Attach `docs/img/og.png` or a few screenshots from `docs/img/` (hammer, swim and dive get the most attention). A short phone video of you shaking the board through the 100 m works even better on Reddit and X.

---

## Reddit: r/esp32 (also fits r/esp8266_esp32 and r/embedded)

**Title:** I made a 10-event motion-controlled decathlon for the ESP-Mosaico (ESP32-S31), with an online leaderboard

**Body:**

Stickman Decathlon is a sports game for the ESP-Mosaico. You play it by moving the board itself:

- **100 m:** shake it as fast as you can
- **Cycling, swimming, javelin, kayak:** tilt in rhythm
- **Shot put and discus:** punch
- **Diving and hammer:** roll a ball around the screen

There are ten events in all: 100 m, cycling 750 m, shot put, discus, swim 200 m, 50 m high diving, hammer, javelin, archery and kayak 200 m.

What's in it:

- **Hot-seat multiplayer:** up to 8 athletes per board, and you pass the board around. There's a full decathlon with points and a podium, plus knockout tournaments.
- **31 nations,** each with a flag drawn in code and a chiptune version of its anthem that plays when you win
- **Ghost racing** against your PB or the world record, slow-motion replays, and a photo finish for close races
- **Wind and rain** in the stadium events. Like real athletics, a 100 m with a tailwind over +2.0 m/s is "wind assisted" and doesn't count as a record.
- **25 trophies** that unlock gear (shades, cape, crown, a night stadium) and victory dances
- **Optional Wi-Fi sync** to a world leaderboard, a daily challenge and a weekly league. The radio is only on while it syncs.
- **Browser install** (ESP Web Tools), and updates over the air after that

Tech, for the curious:

- ESP-IDF 6.1, plain C.
- The 480×480 AMOLED is drawn in 48-row strips into two DMA buffers, running at 40 fps.
- All the art is drawn in code apart from a few kayak sprites.
- The IMU drives everything: a shake detector, tilt-rhythm "strokes" and punch detection.
- The anthems are MIDI files converted at build time into melody and bass tables for a little software synth.
- The leaderboard is a Cloudflare Worker with D1. Syncs are signed per board and sanity-checked.
- Screenshots come straight off the board over USB. That's why they're pixel-perfect.

Play or flash it: https://1verysimple-lab.github.io/stickman-decathlon/
Source: https://github.com/1verysimple-lab/stickman-decathlon

The world records are wide open right now. Happy to answer questions about the motion detection or the renderer.

---

## Reddit: r/WebGames / r/IndieGaming (short)

**Title:** Stickman Decathlon: a 10-event sports game you play by shaking and tilting a little ESP32 board

**Body:** It runs on the ESP-Mosaico dev board, with no phone or PC needed: shake for the 100 m, tilt to swim and paddle, punch to throw. It has 31 nations with their anthems, ghosts, a daily challenge and a world leaderboard you can browse here: https://1verysimple-lab.github.io/stickman-decathlon/

---

## X / Bluesky / Mastodon

Ten events, one stickman, and you play by moving the board 🏃‍♂️🥏🏊

Stickman Decathlon for the #ESP32 S31 ESP-Mosaico: shake, tilt, punch. 31 nations with anthems, ghost racing, a daily challenge and a world leaderboard. Flash it from your browser:
https://1verysimple-lab.github.io/stickman-decathlon/

#esp32 #gamedev #embedded #pixelart

---

## Discord (ESP32 / maker servers)

Built a full decathlon game for the ESP-Mosaico 🎮 Ten motion-controlled events (shake for the 100 m, tilt to swim, punch to throw), hot-seat multiplayer, ghosts and an online leaderboard. You can flash it straight from the browser: https://1verysimple-lab.github.io/stickman-decathlon/
Tell me if you beat my 100 m (10.27 s) 😉

---

## Hackaday tip line (tips@hackaday.com or hackaday.com/submit-a-tip)

**Subject:** Stickman Decathlon: a motion-controlled sports game on the ESP32-S31 ESP-Mosaico

Hi! I built a ten-event decathlon for Espressif's ESP-Mosaico. You play it by moving the board: shake to sprint, tilt in rhythm to swim, cycle and paddle, punch to put the shot. It runs at 40 fps on the 480×480 AMOLED with a strip renderer, plays chiptune anthems for 31 nations from a tiny software synth, and syncs to an online leaderboard (Cloudflare Worker) with ghosts and a daily challenge. Everything is open source and installs from the browser.

Site: https://1verysimple-lab.github.io/stickman-decathlon/
Code: https://github.com/1verysimple-lab/stickman-decathlon
