# Stickman Decathlon

Ten motion-controlled stickman events for the Espressif **ESP-Mosaico (ESP32-S31)**: shake, tilt, punch and spin the board through sprints, throws, a 50 m dive, a velodrome and a kayak duel. You pick your nation, your anthem plays when you win, every event has replays, and there's an optional online leaderboard.

<p>
  <img src="docs/img/menu.png" width="24%" alt="Main menu">
  <img src="docs/img/hammer.png" width="24%" alt="Hammer throw">
  <img src="docs/img/swim.png" width="24%" alt="Swim 200 m">
  <img src="docs/img/dive.png" width="24%" alt="High diving">
  <img src="docs/img/cycle.png" width="24%" alt="Track cycling">
  <img src="docs/img/dash.png" width="24%" alt="100 m dash">
  <img src="docs/img/javelin.png" width="24%" alt="Javelin in the rain">
  <img src="docs/img/trophies.png" width="24%" alt="Trophy room">
  <img src="docs/img/kayak.png" width="24%" alt="Kayak 200 m">
  <img src="docs/img/discus.png" width="24%" alt="Discus">
  <img src="docs/img/archery.png" width="24%" alt="Archery">
  <img src="docs/img/shot.png" width="24%" alt="Shot put">
</p>

**Local multiplayer:** sign up to 8 athletes, then pick up to 4 for a session. You pass the board around, and each event ends with standings and the winner's anthem. A full decathlon ends on a podium.

**Play it:** https://1verysimple-lab.github.io/stickman-decathlon/ (flash it from Chrome or Edge).

**Knockout:** a tournament for 2 to 8 athletes in seed order, one event or a random one per match. Head-to-head hot-seat heats on a bracket, through to the final, the champion's anthem and the CHAMPION trophy.

**Weather:** the stadium events (100 m and the throws) get wind, shown by a flag in the sky: a tailwind helps, a headwind hurts, and the discus feels it most. Like real athletics, a 100 m with a tailwind over +2.0 m/s is wind assisted and can't be a record. Sometimes it rains (a slightly slippery track). The NIGHT STADIUM, with floodlights, a moon and stars, is a gear unlock.

**Photo finish:** when a race is decided by less than 0.05 s, the line freezes on a photo before the result.

**Theme tune:** an original chiptune loop on the menus (Settings > MUSIC).

**Athlete pages:** every name on the online leaderboard links to that athlete's page: bests with world ranks, medals, daily streak, the trophy shelf and a stickman wearing their gear. Boards upload it with each sync.

**Victory dances:** Classic, Windmill, Jumping Jacks and Robot, unlocked with trophies and picked on the GEAR page; only your own athlete dances.

**Trophy room:** 24 trophies per athlete (a milestone in every event, plus specials like Ghost Buster, Top of the World, Combo King and the 8000/9000 decathlon clubs). Some unlock gear your stickman wears: shades, a cape, a rainbow ribbon, a gold headband and a crown.

**Weekly league:** every daily challenge gives points by place (10, 8, 6, 5, 4, 3, 2, then 1 for taking part). The site keeps a Monday-to-Sunday table, crowns a Champion of the week, and shows the crown on their athlete page.

**Daily challenge:** one event a day (UTC) for everyone, sometimes with a twist: TURBO (the whole event runs 20% faster) or MIRROR (left and right swapped, on the steering events). Three tries per athlete, the best counts, a daily world leaderboard on the site, and a streak for days in a row. The board learns the challenge at a sync and uploads its best at the next one.

**Ghost racing:** the four races (100 m, cycling, swim, kayak) record every run. Your best becomes your ghost, and one rival replays it exactly, drawn see-through. Pick MY PB, NATION, REGION or WORLD before the start: syncs upload your PB ghosts and bring back the record holders' runs.

**Battery:** the start screen shows the charge (from the board's fuel gauge). Settings has SCREEN HIGH / MEDIUM / LOW: the AMOLED is the biggest power user, and the Mosaico's cell is only 65 mAh.

**Updates over Wi-Fi:** every sync also checks the website for newer firmware. If there is some, *Settings → Online* offers it. The board downloads it into the spare app slot, checks it, and restarts into it. Records, athletes and Wi-Fi are kept. If a new version ever fails to start, the board goes back to the previous one.

| # | Event | Control |
|---|---|---|
| 1 | 100 m dash | shake |
| 2 | Cycling 750 m | rhythm tilt on the straights, lean in the bends |
| 3 | Shot put | tilt to aim, push |
| 4 | Discus | shake to spin, punch on the buzz |
| 5 | Swim 200 m | push off the block, rhythm tilt, mind your energy, tap at the walls |
| 6 | High diving | roll the ball into trick circles (small = harder, chain across for bonuses) |
| 7 | Hammer throw | roll the ball around the ring, tap in the green |
| 8 | Javelin | rhythm run-up, aim, thrust |
| 9 | Archery | steady the sway, tap to shoot |
| 10 | Kayak 200 m | tilt left / right in rhythm |

## Build

ESP-IDF v6.1.1.

```sh
idf.py build
./flash.ps1          # Windows helper: resets into download mode and flashes on the right COM port
python tools/release.py   # copy the build to docs/firmware for the web flasher
```

## Screenshots

Plug the board into the PC with the game running (firmware 1.13.0 or newer), then:

```sh
python tools/screenshot.py              # press Enter for each shot, q + Enter to quit
python tools/screenshot.py --every 1    # a shot every second while you play (Ctrl+C stops)
python tools/screenshot.py --scale 2    # 960 x 960 pictures
```

The pictures are saved as pixel-perfect PNGs in `screenshots/`. The board sends each frame over USB in about 0.3 s, and the game keeps running at full speed. The script needs `pyserial`.

## Layout

- `main/`: the game. `app.c` holds the menus. There's one `ev_*.c` per event, plus the shared code: `arena.c`, `stickman.c`, `rewind.c` (replays), `countries.c` (flags and anthems), `online.c` (Wi-Fi sync).
- `anthems/`: anthem MIDIs, converted at build time by `tools/midi2tune.py`.
- `server/`: the leaderboard API (Cloudflare Worker + D1).
- `docs/`: the GitHub Pages site and web flasher.

**Flash layout** (16 MB): NVS at 0x9000 holds records, athletes and Wi-Fi details. It never moves, so updates keep them. The flash also holds two 3 MB app slots and a 256 KB `lb` NVS partition for the leaderboard cache.

## Credits

- **Anthem melodies:** ["National anthems of the world"](https://github.com/Maicarons/openttd-national-anthem-1) by Maicarons, CC BY 4.0. They're reduced to a chiptune melody and bass, and shortened.
- **Web flashing:** [ESP Web Tools](https://github.com/esphome/esp-web-tools) and [esptool-js](https://github.com/espressif/esptool-js).
- **Flags on the website:** [flag-icons](https://github.com/lipis/flag-icons).

Sound effects and kayak art are original, made for this game. Stickman Decathlon is an original fan-made game and isn't affiliated with Espressif.
