/*
 * Stickman Decathlon leaderboard API: Cloudflare Worker + D1.
 *
 *   GET  /v1/time       "T <unix>"                     (boards have no clock)
 *   POST /v1/register   "T <t>\nP <nonce>"             -> "ID <id>\nKEY <key>"
 *   POST /v1/sync       signed text body (see below)   -> records, line based
 *   GET  /v1/board      JSON for the website (cached 60 s)
 *
 * Boards talk plain text (tiny, no JSON parser on the device). The website gets JSON.
 *
 * Sync body (X-Dev: <id>, X-Sig: hex HMAC-SHA256(key, body)):
 *   T <server time from /v1/time>
 *   FW <firmware version>
 *   C <cc> <cc> ...            countries of the athletes on this board
 *   S <ev> <rules> <tag> <cc> <perf>     one line per athlete record
 *
 * Anti-spam (the firmware is public, so nothing on the board is truly secret):
 * proof of work + per-IP-per-day limit on registration, a per-board key so
 * syncs are signed and a bad board can be banned, timestamp window + replay
 * guard, one sync per 30 s per board, per-event sanity bounds, tag filter.
 */

const EVENTS = {
  // key: [lower is better, min, max, unit]
  "100m":    [true,   8.5,  60, "S"],
  "cycle":   [true,  35.0, 300, "S"],
  "shot":    [false,  0.5,  30, "M"],
  "discus":  [false,  1.0,  80, "M"],
  "swim":    [true,  12.0, 300, "S"],
  "dive":    [false,  0.0, 150, "PTS"],
  "hammer":  [false,  1.0,  95, "M"],
  "javelin": [false,  0.5, 110, "M"],
  "archery": [false,  0.0,  60, "PTS"],
  "kayak":   [true,  25.0, 300, "S"],
  "deca":    [false,  1.0, 14000, "PTS"],   // full decathlon total (sum of the 10 events)
};

const REGIONS = {
  nordic: ["se", "no", "dk", "fi", "is", "ee"],
  europe: ["gb", "de", "fr", "it", "es", "nl", "be", "pl", "pt", "ie", "at", "hu", "ua", "gr", "tr"],
  americas: ["us", "ca", "mx", "br", "ar"],
  asiapac: ["jp", "kr", "cn", "in", "au"],
};
const REGION_OF = {};
for (const [r, list] of Object.entries(REGIONS)) for (const cc of list) REGION_OF[cc] = r;

// ghost racing: the four races, with their distance in decimetres
const RACE_DM = { "100m": 1000, "cycle": 7500, "swim": 2000, "kayak": 2000 };
const GHOST_DT = 0.2;          // seconds per sample
const MAX_GHOSTS = 40;         // per sync

// ---- daily challenge: one event a day (UTC), the same for everyone ----
const DAILY_EVENTS = ["100m", "cycle", "shot", "discus", "swim", "dive", "hammer", "javelin", "archery", "kayak"];
const MIRROR_OK = new Set(["dive", "hammer", "archery", "cycle"]);   // events you steer with tilt
const TWISTS = ["NONE", "TURBO", "MIRROR"];
const DAILY_TOP = 5;          // in the sync reply

function dayHash(day) {
  let h = (day * 2654435761) >>> 0;
  h ^= h >>> 15; h = Math.imul(h, 0x2c1b3c6d) >>> 0; h ^= h >>> 12;
  return h >>> 0;
}

function challenge(day) {
  const pick = (d) => DAILY_EVENTS[dayHash(d) % DAILY_EVENTS.length];
  let ev = pick(day);
  if (ev === pick(day - 1)) ev = DAILY_EVENTS[(DAILY_EVENTS.indexOf(ev) + 1) % DAILY_EVENTS.length];
  const r = dayHash(day * 7919 + 101) % 4;  // half the days plain, a quarter TURBO, a quarter MIRROR
  const twist = r < 2 ? "NONE" : r === 2 || !MIRROR_OK.has(ev) ? "TURBO" : "MIRROR";
  return { day, ev, twist };
}

const today = () => Math.floor(now() / 86400);

// ---- weekly league: daily-challenge places give points, Monday to Sunday (UTC) ----
const WEEK_PTS = [10, 8, 6, 5, 4, 3, 2];   // then 1 for taking part
const weekStart = (day) => day - ((day + 3) % 7);   // day 0 (1 Jan 1970) was a Thursday
const WEEKS_BACK = 12;

const POW_BITS = 18;
const TIME_WINDOW = 600;      // seconds either way
const SYNC_GAP = 30;          // seconds between syncs per board
const REG_PER_IP_DAY = 5;
const MAX_LINES = 60;
const BAD_WORDS = ["FUCK", "SHIT", "CUNT", "NAZI", "NIGG", "FAG", "RAPE", "PISS", "COCK", "DICK", "PUSS", "SLUT", "WHORE", "KKK"];

const now = () => Math.floor(Date.now() / 1000);
const hex = (buf) => [...new Uint8Array(buf)].map((b) => b.toString(16).padStart(2, "0")).join("");
const unhex = (s) => new Uint8Array(s.match(/../g).map((h) => parseInt(h, 16)));
const enc = new TextEncoder();

async function sha256(s) {
  return new Uint8Array(await crypto.subtle.digest("SHA-256", enc.encode(s)));
}

async function hmacHex(keyHex, body) {
  const key = await crypto.subtle.importKey("raw", unhex(keyHex), { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
  return hex(await crypto.subtle.sign("HMAC", key, enc.encode(body)));
}

function safeEqual(a, b) {
  if (a.length !== b.length) return false;
  let d = 0;
  for (let i = 0; i < a.length; i++) d |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return d === 0;
}

function randomHex(bytes) {
  const b = new Uint8Array(bytes);
  crypto.getRandomValues(b);
  return hex(b);
}

const text = (body, status = 200) =>
  new Response(body, { status, headers: { "content-type": "text/plain; charset=utf-8" } });

const CORS = {
  "access-control-allow-origin": "*",
  "access-control-allow-methods": "GET, OPTIONS",
  "access-control-max-age": "86400",
};

function fields(body) {
  const out = {};
  for (const line of body.split("\n")) {
    const sp = line.indexOf(" ");
    if (sp > 0) {
      const k = line.slice(0, sp);
      if (k === "S" || k === "G" || k === "Y" || k === "A") (out[k] ||= []).push(line.slice(sp + 1));
      else out[k] = line.slice(sp + 1).trim();
    }
  }
  return out;
}

function cleanTag(raw) {
  const tag = raw.replace(/_/g, " ").toUpperCase();
  if (!/^[A-Z0-9 .\-]{1,8}$/.test(tag) || !tag.trim()) return null;
  const squashed = tag.replace(/[^A-Z]/g, "");
  if (BAD_WORDS.some((w) => squashed.includes(w))) return null;
  return tag.trim();
}

/* A ghost: one char per 0.2 s ('0' + decimetres gained, 0..63). It must cover the
 * whole race, and last as long as the time it claims. */
function validGhost(ev, fin, data) {
  if (!/^[0-o]{5,800}$/.test(data) || !Number.isFinite(fin)) return false;
  let sum = 0;
  for (let i = 0; i < data.length; i++) sum += data.charCodeAt(i) - 48;
  const span = (data.length - 1) * GHOST_DT;
  return sum >= RACE_DM[ev] * 0.95 && sum <= RACE_DM[ev] * 1.15 && span >= fin - 0.3 && span <= fin + 0.7;
}

/* ---------------- handlers ---------------- */

async function register(req, env) {
  const f = fields(await req.text());
  const t = parseInt(f.T, 10), nonce = f.P;
  if (!Number.isFinite(t) || Math.abs(t - now()) > TIME_WINDOW || !/^\d{1,10}$/.test(nonce || "")) {
    return text("ERR time", 400);
  }
  const d = await sha256(`SDREG|${t}|${nonce}`);
  if (d[0] !== 0 || d[1] !== 0 || (d[2] >> (24 - POW_BITS)) !== 0) return text("ERR pow", 400);

  const day = Math.floor(now() / 86400);
  const ip = req.headers.get("cf-connecting-ip") || "?";
  const iph = hex(await sha256(`${env.SALT || "sd"}|${day}|${ip}`)).slice(0, 24);
  const row = await env.DB.prepare("SELECT n FROM reglog WHERE iph = ? AND day = ?").bind(iph, day).first();
  if (row && row.n >= REG_PER_IP_DAY) return text("ERR limit", 429);
  const id = randomHex(16), key = randomHex(32);
  await env.DB.batch([
    env.DB.prepare("INSERT INTO devices (id, key, created) VALUES (?, ?, ?)").bind(id, key, now()),
    env.DB.prepare("INSERT INTO reglog (iph, day, n) VALUES (?, ?, 1) ON CONFLICT (iph, day) DO UPDATE SET n = n + 1").bind(iph, day),
    env.DB.prepare("DELETE FROM reglog WHERE day < ?").bind(day - 2),
  ]);
  return text(`ID ${id}\nKEY ${key}\n`);
}

async function sync(req, env) {
  const id = req.headers.get("x-dev") || "", sig = (req.headers.get("x-sig") || "").toLowerCase();
  const body = await req.text();
  if (!/^[0-9a-f]{32}$/.test(id) || !/^[0-9a-f]{64}$/.test(sig) || body.length > 24000) return text("ERR bad", 400);
  const dev = await env.DB.prepare("SELECT key, last_sync, last_t, banned FROM devices WHERE id = ?").bind(id).first();
  if (!dev) return text("ERR unknown", 401);
  if (!safeEqual(await hmacHex(dev.key, body), sig)) return text("ERR sig", 401);
  if (dev.banned) return text("ERR banned", 403);
  if (now() - dev.last_sync < SYNC_GAP) return text("ERR soon", 429);
  const f = fields(body);
  const t = parseInt(f.T, 10);
  if (!Number.isFinite(t) || Math.abs(t - now()) > TIME_WINDOW || t <= dev.last_t) return text("ERR time", 400);
  const fw = (f.FW || "").slice(0, 24);

  // ---- store scores (keep each athlete's best) ----
  const stmts = [];
  let accepted = 0;
  for (const line of (f.S || []).slice(0, MAX_LINES)) {
    const [ev, rulesS, tagRaw, cc, perfS] = line.trim().split(/\s+/);
    const meta = EVENTS[ev];
    const rules = parseInt(rulesS, 10), perf = parseFloat(perfS);
    const tag = cleanTag(tagRaw || "");
    if (!meta || !(rules >= 1 && rules <= 99) || !tag || !REGION_OF[cc] || !Number.isFinite(perf)) continue;
    if (perf < meta[1] || perf > meta[2]) continue;       // not humanly (stickmanly) possible
    // rules-specific floors: swim 2 is a 50 m pool race (the old ring game's times were far quicker)
    if (ev === "swim" && rules >= 2 && perf < 25) continue;
    const sk = meta[0] ? perf : -perf;
    stmts.push(env.DB.prepare(
      `INSERT INTO scores (device, tag, cc, region, ev, rules, perf, sk, fw, at) VALUES (?,?,?,?,?,?,?,?,?,?)
       ON CONFLICT (device, tag, ev, rules) DO UPDATE SET perf = excluded.perf, sk = excluded.sk, cc = excluded.cc,
         region = excluded.region, fw = excluded.fw, at = excluded.at WHERE excluded.sk < scores.sk`
    ).bind(id, tag, cc, REGION_OF[cc], ev, rules, perf, sk, fw, now()));
    accepted++;
  }
  stmts.push(env.DB.prepare("UPDATE devices SET last_sync = ?, last_t = ? WHERE id = ?").bind(now(), t, id));
  await env.DB.batch(stmts);

  // ---- ghosts: keep one only if it is the run behind that athlete's stored best ----
  for (const line of (f.G || []).slice(0, MAX_GHOSTS)) {
    const [ev, rulesS, tagRaw, cc, finS, data] = line.trim().split(/\s+/);
    const tag = cleanTag(tagRaw || ""), rules = parseInt(rulesS, 10), fin = parseFloat(finS);
    if (!RACE_DM[ev] || !tag || !REGION_OF[cc] || !validGhost(ev, fin, data || "")) continue;
    const best = await env.DB.prepare("SELECT perf FROM scores WHERE device = ? AND tag = ? AND ev = ? AND rules = ?")
      .bind(id, tag, ev, rules).first();
    if (!best || Math.abs(best.perf - fin) > 0.011) continue;
    await env.DB.prepare(
      `INSERT INTO ghosts (device, tag, ev, rules, perf, data, at) VALUES (?,?,?,?,?,?,?)
       ON CONFLICT (device, tag, ev, rules) DO UPDATE SET perf = excluded.perf, data = excluded.data, at = excluded.at`
    ).bind(id, tag, ev, rules, fin, data, now()).run();
  }

  // ---- athlete profiles: trophy shelf, gear, dance, daily streak ----
  for (const line of (f.A || []).slice(0, 8)) {
    const [tagRaw, cc, trS, gearS, danceS, streakS] = line.trim().split(/\s+/);
    const tag = cleanTag(tagRaw || "");
    const tr = parseInt(trS, 16), gear = parseInt(gearS, 10), dance = parseInt(danceS, 10), streak = parseInt(streakS, 10);
    if (!tag || !REGION_OF[cc] || !(tr >= 0 && tr < 2 ** 26) || !(gear >= 0 && gear < 64) ||
        !(dance >= 0 && dance < 8) || !(streak >= 0 && streak < 100000)) continue;
    await env.DB.prepare(
      `INSERT INTO athletes (device, tag, cc, trophies, gear, dance, streak, at) VALUES (?,?,?,?,?,?,?,?)
       ON CONFLICT (device, tag) DO UPDATE SET cc = excluded.cc, trophies = excluded.trophies, gear = excluded.gear,
         dance = excluded.dance, streak = excluded.streak, at = excluded.at`
    ).bind(id, tag, cc, tr, gear, dance, streak, now()).run();
  }

  // ---- daily challenge results: today's (or yesterday's, if synced late) best per athlete ----
  for (const line of (f.Y || []).slice(0, 16)) {
    const [dayS, ev, rulesS, tagRaw, cc, perfS] = line.trim().split(/\s+/);
    const day = parseInt(dayS, 10), rules = parseInt(rulesS, 10), perf = parseFloat(perfS);
    const tag = cleanTag(tagRaw || ""), meta = EVENTS[ev];
    if (!(day === today() || day === today() - 1) || challenge(day).ev !== ev) continue;
    if (!meta || !tag || !REGION_OF[cc] || !Number.isFinite(perf) || perf < meta[1] || perf > meta[2]) continue;
    if (ev === "swim" && rules >= 2 && perf < 25) continue;
    const sk = meta[0] ? perf : -perf;
    await env.DB.prepare(
      `INSERT INTO daily (day, device, tag, cc, ev, rules, perf, sk, at) VALUES (?,?,?,?,?,?,?,?,?)
       ON CONFLICT (day, device, tag) DO UPDATE SET perf = excluded.perf, sk = excluded.sk, cc = excluded.cc, at = excluded.at
       WHERE excluded.sk < daily.sk`
    ).bind(day, id, tag, cc, ev, rules, perf, sk, now()).run();
  }

  // ---- records back: newest rules per event, world top 3, nation + region bests ----
  const ccs = [...new Set((f.C || "").split(/\s+/).filter((c) => REGION_OF[c]))].slice(0, 8);
  const regions = [...new Set(ccs.map((c) => REGION_OF[c]))];
  // the board caches the 10 events only; decathlon totals are for the website
  const latest = await env.DB.prepare("SELECT ev, MAX(rules) AS rules FROM scores WHERE ev != 'deca' GROUP BY ev").all();
  let out = `OK ${accepted}\n`;
  for (const { ev, rules } of latest.results) {
    out += `E ${ev} ${rules}\n`;
    const top = await env.DB.prepare(
      "SELECT perf, tag, cc FROM scores WHERE ev = ? AND rules = ? ORDER BY sk LIMIT 3").bind(ev, rules).all();
    for (const r of top.results) out += `W ${r.perf} ${r.tag.replace(/ /g, "_")} ${r.cc}\n`;
    for (const cc of ccs) {
      const r = await env.DB.prepare(
        "SELECT perf, tag FROM scores WHERE ev = ? AND rules = ? AND cc = ? ORDER BY sk LIMIT 1").bind(ev, rules, cc).first();
      if (r) out += `N ${cc} ${r.perf} ${r.tag.replace(/ /g, "_")}\n`;
    }
    for (const reg of regions) {
      const r = await env.DB.prepare(
        "SELECT perf, tag, cc FROM scores WHERE ev = ? AND rules = ? AND region = ? ORDER BY sk LIMIT 1").bind(ev, rules, reg).first();
      const asker = ccs.find((c) => REGION_OF[c] === reg);
      if (r) out += `R ${asker} ${r.perf} ${r.tag.replace(/ /g, "_")} ${r.cc}\n`;
    }
    // ghosts of the fastest runs that have one: world, each nation, each region
    if (RACE_DM[ev]) {
      const G = (where, ...args) => env.DB.prepare(
        `SELECT g.tag, g.perf, g.data, s.cc FROM ghosts g JOIN scores s USING (device, tag, ev, rules)
          WHERE g.ev = ? AND g.rules = ? ${where} ORDER BY g.perf LIMIT 1`).bind(ev, rules, ...args).first();
      const line = (kind, ask, g) => g ? `G ${kind} ${ev} ${rules} ${ask} ${g.tag.replace(/ /g, "_")} ${g.cc} ${g.perf} ${g.data}\n` : "";
      out += line("W", "-", await G(""));
      for (const cc of ccs) out += line("N", cc, await G("AND s.cc = ?", cc));
      for (const reg of regions) out += line("R", ccs.find((c) => REGION_OF[c] === reg), await G("AND s.region = ?", reg));
    }
  }
  // today's challenge and its leaders
  const ch = challenge(today());
  out += `D ${ch.day} ${ch.ev} ${ch.twist} ${86400 - (now() % 86400)}\n`;
  const dtop = await env.DB.prepare(
    "SELECT perf, tag, cc FROM daily WHERE day = ? ORDER BY sk LIMIT ?").bind(ch.day, DAILY_TOP).all();
  for (const r of dtop.results) out += `DT ${r.perf} ${r.tag.replace(/ /g, "_")} ${r.cc}\n`;
  return text(out);
}

async function board(req, env, ctx) {
  const cache = caches.default;
  const hit = await cache.match(req);
  if (hit) return hit;
  const latest = await env.DB.prepare("SELECT ev, MAX(rules) AS rules FROM scores GROUP BY ev").all();
  const events = {};
  for (const { ev, rules } of latest.results) {
    const meta = EVENTS[ev] || [true, 0, 0, ""];
    const top = await env.DB.prepare(
      "SELECT device, tag, cc, perf, at FROM scores WHERE ev = ? AND rules = ? ORDER BY sk LIMIT 20").bind(ev, rules).all();
    const nations = await env.DB.prepare(
      `SELECT cc, tag, perf FROM (SELECT cc, tag, perf, ROW_NUMBER() OVER (PARTITION BY cc ORDER BY sk) AS rn
         FROM scores WHERE ev = ? AND rules = ?) WHERE rn = 1`).bind(ev, rules).all();
    events[ev] = { rules, lower: meta[0], unit: meta[3], top: top.results, nations: nations.results };
  }
  // every athlete's best in every event (current rules), for the site's all-round table.
  // Athletes are told apart by board + tag; the board id itself is never published.
  const all = await env.DB.prepare(
    `SELECT s.device, s.tag, s.cc, s.ev, s.perf, s.at FROM scores s
       JOIN (SELECT ev, MAX(rules) AS r FROM scores GROUP BY ev) l ON s.ev = l.ev AND s.rules = l.r
     LIMIT 5000`).all();
  const short = {}, byKey = {};
  for (const r of all.results) {
    short[r.device] ||= hex(await sha256(`${env.SALT || "sd"}|ath|${r.device}`)).slice(0, 10);
    const k = `${short[r.device]}|${r.tag}`;
    const a = (byKey[k] ||= { id: k.replace("|", "-"), tag: r.tag, cc: r.cc, at: 0, best: {} });
    a.best[r.ev] = r.perf;
    if (r.at > a.at) { a.at = r.at; a.cc = r.cc; }
  }
  const meta = await env.DB.prepare("SELECT device, tag, cc, trophies, gear, dance, streak, at FROM athletes LIMIT 2000").all();
  for (const m of meta.results) {
    short[m.device] ||= hex(await sha256(`${env.SALT || "sd"}|ath|${m.device}`)).slice(0, 10);
    const k = `${short[m.device]}|${m.tag}`;
    const a = (byKey[k] ||= { id: k.replace("|", "-"), tag: m.tag, cc: m.cc, at: m.at, best: {} });
    Object.assign(a, { trophies: m.trophies, gear: m.gear, dance: m.dance, streak: m.streak });
  }
  // event top lists link to athlete pages
  for (const e of Object.values(events)) {
    for (const r of e.top) {
      if (r.device) {
        short[r.device] ||= hex(await sha256(`${env.SALT || "sd"}|ath|${r.device}`)).slice(0, 10);
        r.id = `${short[r.device]}-${r.tag}`;
        delete r.device;
      }
    }
  }
  // ---- weekly league + past champions ----
  const ws = weekStart(today());
  const drows = await env.DB.prepare(
    "SELECT day, device, tag, cc, sk FROM daily WHERE day >= ? AND day <= ? ORDER BY day, sk LIMIT 20000")
    .bind(ws - WEEKS_BACK * 7, ws + 6).all();
  const weeks = {};   // week start -> athlete key -> {pts, days}
  let curDay = null, place = 0;
  for (const r of drows.results) {
    if (r.day !== curDay) { curDay = r.day; place = 0; }
    short[r.device] ||= hex(await sha256(`${env.SALT || "sd"}|ath|${r.device}`)).slice(0, 10);
    const k = `${short[r.device]}-${r.tag}`;
    const w = (weeks[weekStart(r.day)] ||= {});
    const e = (w[k] ||= { id: k, tag: r.tag, cc: r.cc, points: 0, days: 0 });
    e.points += WEEK_PTS[place] ?? 1;
    e.days++;
    place++;
  }
  const ranked = (w) => Object.values(w || {}).sort((a, b) => b.points - a.points || b.days - a.days);
  const champions = [];
  for (let s = ws - 7; s >= ws - WEEKS_BACK * 7; s -= 7) {
    const top = ranked(weeks[s])[0];
    if (top) champions.push({ week: s, ...top });
  }
  const weekly = { start: ws, ends_in: (ws + 7) * 86400 - now(), table: ranked(weeks[ws]).slice(0, 20), champions };
  for (const c of champions) if (byKey[c.id.replace("-", "|")]) byKey[c.id.replace("-", "|")].weekly_wins =
    (byKey[c.id.replace("-", "|")].weekly_wins || 0) + 1;

  const athletes = Object.values(byKey);
  const dailyOf = async (day, n) => {
    const ch = challenge(day), meta = EVENTS[ch.ev];
    const top = await env.DB.prepare(
      "SELECT tag, cc, perf FROM daily WHERE day = ? ORDER BY sk LIMIT ?").bind(day, n).all();
    return { ...ch, lower: meta[0], unit: meta[3], top: top.results };
  };
  const daily = { today: await dailyOf(today(), 20), yesterday: await dailyOf(today() - 1, 3),
                  resets_in: 86400 - (now() % 86400) };
  const res = new Response(JSON.stringify({ updated: now(), events, athletes, daily, weekly }), {
    headers: { "content-type": "application/json", "cache-control": "public, max-age=60", ...CORS },
  });
  ctx.waitUntil(cache.put(req, res.clone()));
  return res;
}

export default {
  async fetch(req, env, ctx) {
    const url = new URL(req.url);
    try {
      if (req.method === "OPTIONS") return new Response(null, { headers: CORS });
      if (url.pathname === "/v1/time" && req.method === "GET") return text(`T ${now()}\n`);
      if (url.pathname === "/v1/register" && req.method === "POST") return await register(req, env);
      if (url.pathname === "/v1/sync" && req.method === "POST") return await sync(req, env);
      if (url.pathname === "/v1/board" && req.method === "GET") return await board(req, env, ctx);
      if (url.pathname === "/") return text("Stickman Decathlon leaderboard API\n");
      return text("ERR not found", 404);
    } catch (e) {
      console.error(e);
      return text("ERR server", 500);
    }
  },
};
