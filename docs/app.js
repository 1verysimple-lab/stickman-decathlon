// Stickman Decathlon site: event cards + live leaderboard.
const EVENTS = [
  ["100m", "100 M DASH", "Shake the board as fast as you can. Stay still on SET."],
  ["cycle", "CYCLING 750 M", "Tilt-pedal the straights, lean through the bends."],
  ["shot", "SHOT PUT", "Tilt to aim, then one hard push."],
  ["discus", "DISCUS", "Shake to spin up, punch on the buzz."],
  ["swim", "SWIM 200 M", "Push off the block, tilt in rhythm, save energy, tap at every wall."],
  ["dive", "HIGH DIVING", "Roll the ball into trick circles, rip the entry."],
  ["hammer", "HAMMER THROW", "Roll the ball round the ring, tap in the green."],
  ["javelin", "JAVELIN", "Rhythm run-up, aim, thrust before the line."],
  ["archery", "ARCHERY", "Fight the sway, tap to loose six arrows."],
  ["kayak", "KAYAK 200 M", "Tilt left-right in rhythm, lean deeper as you go."],
];
const NATIONS = { us: "USA", gb: "Britain", de: "Germany", fr: "France", it: "Italy", es: "Spain", se: "Sweden",
  no: "Norway", dk: "Denmark", fi: "Finland", is: "Iceland", nl: "Netherlands", be: "Belgium", pl: "Poland",
  pt: "Portugal", ie: "Ireland", at: "Austria", hu: "Hungary", ee: "Estonia", ua: "Ukraine", gr: "Greece",
  tr: "Turkey", jp: "Japan", kr: "Korea", cn: "China", in: "India", br: "Brazil", ar: "Argentina", ca: "Canada",
  mx: "Mexico", au: "Australia" };

const $ = (id) => document.getElementById(id);
const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
const flag = (cc) => (NATIONS[cc] ? `<span class="fi fi-${cc}"></span>` : "");

const ICONS = { discus: "🥏", archery: "🎯", kayak: "🛶" };
const SHOTS = { "100m": "dash", cycle: "cycle", shot: "shot", discus: "discus", swim: "swim", dive: "dive", hammer: "hammer", javelin: "javelin", archery: "archery", kayak: "kayak" };
$("event-grid").innerHTML = EVENTS.map(([k, name, how], i) =>
  `<div class="card">${SHOTS[k] ? `<img class="shot" src="img/${SHOTS[k]}.png" alt="${name} screenshot" loading="lazy">` : `<div class="ph" aria-hidden="true">${ICONS[k] || "🏅"}</div>`}<span class="n">EVENT ${i + 1}</span><h3>${name}</h3><p>${how}</p></div>`).join("");

// hero: cycle through the screenshots
{
  const imgs = [...document.querySelectorAll("#hero-screen img")];
  let i = 0;
  if (!matchMedia("(prefers-reduced-motion: reduce)").matches) {
    setInterval(() => { imgs[i].classList.remove("on"); i = (i + 1) % imgs.length; imgs[i].classList.add("on"); }, 2600);
  }
}

// click any screenshot to see it big
document.addEventListener("click", (e) => {
  const im = e.target.closest(".card img.shot, .gallery img, .qr-row img, #hero-screen img");
  const dlg = $("shot-dlg");
  if (im) {
    $("shot-img").src = im.src;
    $("shot-img").alt = im.alt;
    $("shot-cap").textContent = im.closest("figure")?.querySelector("figcaption")?.textContent || im.alt;
    dlg.showModal();
  } else if (e.target === dlg || e.target.closest("#shot-dlg")) {
    dlg.close();
  }
});

fetch("firmware/version.json").then((r) => r.json())
  .then((v) => { $("fw-version").textContent = `Firmware ${v.version} · ${(v.app_bytes / 1048576).toFixed(1)} MB`; })
  .catch(() => {});

let data = null, view = "overview", current = "100m", athId = "";

// the board's trophy room, same order as trophies.h (bits in the sync)
const TROPHIES = [
  ["SPEEDSTER", "100 m under 11.00 s", 0], ["TRACK STAR", "Cycling under 66 s", 0], ["IRON ARM", "Shot put over 22.5 m", 0],
  ["FRISBEE PRO", "Discus over 68 m", 0], ["TORPEDO", "Swim under 48 s", 0], ["HIGH FLYER", "A 25-point dive", 0],
  ["THOR", "Hammer over 50 m", 0], ["SPEAR MASTER", "Javelin over 55 m", 0], ["ROBIN HOOD", "56 points in archery", 0],
  ["RIVER RAPID", "Kayak under 36 s", 0], ["FIRST GOLD", "Win a race", 1], ["GHOST BUSTER", "Beat a ghost", 1],
  ["NATIONAL HERO", "Beat your nation record", 1], ["TOP OF THE WORLD", "Beat the world record", 2],
  ["FLIP TURNER", "3 perfect turns in a swim", 1], ["COMBO KING", "A 3-trick dive combo", 1],
  ["DECATHLETE", "Finish a decathlon", 0], ["8000 CLUB", "8000 decathlon points", 1], ["9000 CLUB", "9000 decathlon points", 2],
  ["ALL-ROUNDER", "A result in all 10 events", 1], ["TURBO CHARGED", "Finish a TURBO daily", 0],
  ["ON A ROLL", "3-day daily streak", 1], ["IRON WILL", "7-day daily streak", 2], ["PARTY ANIMAL", "Win a hot-seat event", 0],
  ["CHAMPION", "Win a knockout tournament", 2],
];
const GEAR = ["Shades", "Cape", "Rainbow ribbon", "Gold headband", "Crown", "Night stadium"];
const DANCES = ["Classic", "Windmill", "Jumping jacks", "Robot"];
const athLink = (id, tag) => (id ? `<a class="ath" href="#athlete=${encodeURIComponent(id)}">${esc(tag)}</a>` : esc(tag));
const MEDAL = ["🥇", "🥈", "🥉"];
const nation = (cc) => `${flag(cc)}${esc(NATIONS[cc] || cc)}`;
const evName = (k) => (EVENTS.find((e) => e[0] === k) || [k, k])[1];

function fmt(ev, perf) {
  const unit = data?.events?.[ev]?.unit || (ev === "deca" ? "PTS" : "");
  return unit === "PTS" ? `${Math.round(perf)} PTS` : `${perf.toFixed(2)} ${unit}`;
}

/* world rank of an athlete's mark in an event: 0-based, or -1 */
function worldPlace(ev, a) {
  const top = data?.events?.[ev]?.top || [];
  return top.findIndex((r) => r.tag === a.tag && r.perf === a.best[ev]);
}

function rowsOrEmpty(list, cols, render) {
  return list.length ? list.map(render).join("") : `<tr><td colspan="${cols}" class="muted">No records yet. Be the first to sync!</td></tr>`;
}

/* ---- athlete pages ---- */
// the stickman in a victory pose, wearing their gear (bits as on the board)
function figure(gear) {
  const g = (b) => (gear & (1 << b)) !== 0;
  const band = g(3) ? "#ffc828" : "#e53935";
  return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 120 150" aria-hidden="true">
    <defs><linearGradient id="rb" x1="0" x2="1"><stop offset="0" stop-color="#e53935"/><stop offset=".33" stop-color="#ff9a00"/>
      <stop offset=".66" stop-color="#ffe14a"/><stop offset="1" stop-color="#3cc85a"/></linearGradient></defs>
    ${g(1) ? `<path d="M56 40 L30 58 L22 118 L60 80 Z" fill="#b9142a"/>` : ""}
    <g stroke-linecap="round" fill="none">
      <path d="M60 84 L48 140" stroke="#c9a52e" stroke-width="8"/>
      <path d="M60 40 L60 84" stroke="#ffd63c" stroke-width="11"/>
      <path d="M60 46 L42 30 L38 12" stroke="#c9a52e" stroke-width="6"/>
      <path d="M60 84 L72 140" stroke="#ffd63c" stroke-width="8"/>
      <path d="M60 46 L80 30 L84 12" stroke="#ffd63c" stroke-width="6"/>
      <path d="M50 24 C 40 22, 34 32, 22 28" stroke="${g(2) ? "url(#rb)" : band}" stroke-width="4"/>
    </g>
    <circle cx="60" cy="24" r="11" fill="#fff"/>
    <path d="M49 22 L71 21" stroke="${band}" stroke-width="4" stroke-linecap="round"/>
    ${g(0) ? `<rect x="61" y="24" width="11" height="4" rx="1.5" fill="#111"/>` : ""}
    ${g(4) ? `<path d="M50 14 L52 5 L56 11 L60 3 L64 11 L68 5 L70 14 Z" fill="#ffc828"/>` : ""}
  </svg>`;
}

function showAthlete(id) {
  const a = (data?.athletes || []).find((x) => x.id === id);
  if (!a) {
    $("ath-name").textContent = "Athlete not found";
    $("ath-nation").textContent = $("ath-chips").innerHTML = $("ath-bests").innerHTML = $("ath-shelf").innerHTML = "";
    $("ath-fig").innerHTML = "";
    return;
  }
  $("ath-fig").innerHTML = figure(a.gear || 0);
  $("ath-name").textContent = a.tag;
  $("ath-nation").innerHTML = `${flag(a.cc)} ${esc(NATIONS[a.cc] || a.cc)}`;
  const tr = a.trophies || 0;
  const got = TROPHIES.filter((_, i) => tr & (1 << i)).length;
  // world ranks from the event top lists
  const evs = [["deca", "DECATHLON TOTAL"], ...EVENTS.map(([k, n]) => [k, n])];
  let medals = 0;
  const rows = evs.filter(([k]) => a.best[k] != null).map(([k, n]) => {
    const top = data?.events?.[k]?.top || [];
    const r = top.findIndex((x) => x.id === a.id);
    if (r >= 0 && r < 3) medals++;
    const rank = r >= 0 ? `${MEDAL[r] || ""} #${r + 1}` : `<span class="muted">outside top ${top.length}</span>`;
    return `<tr><td>${n}</td><td class="r">${fmt(k, a.best[k])}</td><td class="r">${rank}</td></tr>`;
  });
  $("ath-bests").innerHTML = rows.join("") || `<tr><td colspan="3" class="muted">No synced results yet.</td></tr>`;
  const worn = GEAR.filter((_, i) => (a.gear || 0) & (1 << i));
  $("ath-chips").innerHTML = [
    `<span class="chip">🏆 ${got}/${TROPHIES.length} trophies</span>`,
    `<span class="chip">🥇 ${medals} world medal${medals === 1 ? "" : "s"}</span>`,
    a.streak ? `<span class="chip">🔥 ${a.streak}-day streak</span>` : "",
    a.weekly_wins ? `<span class="chip gear">👑 Champion of the week ×${a.weekly_wins}</span>` : "",
    a.dance != null ? `<span class="chip">💃 ${DANCES[a.dance] || "Classic"}</span>` : "",
    ...worn.map((w) => `<span class="chip gear">${w}</span>`),
  ].join("");
  $("ath-shelf").innerHTML = a.trophies == null
    ? `<p class="muted">This athlete's board hasn't synced its trophy room yet (firmware 1.10 or newer).</p>`
    : TROPHIES.map(([n, how, tier], i) => {
      const has = (tr & (1 << i)) !== 0;
      return `<div class="tro ${has ? "t" + tier : "locked"}"><span class="cup">🏆</span><b>${n}</b><span>${how}</span></div>`;
    }).join("");
  $("ath-shared").textContent = "";
  document.title = `${a.tag} · Stickman Decathlon`;
}

const athUrl = () => `${location.origin}${location.pathname}#athlete=${encodeURIComponent(athId)}`;

$("ath-share").addEventListener("click", async () => {
  const url = athUrl();
  try {
    await navigator.clipboard.writeText(url);
    $("ath-shared").textContent = "✅ Link copied! Paste it anywhere.";
  } catch {
    window.prompt("Copy this link:", url);   // no clipboard access: let them copy it by hand
  }
});

/* ---- share card: a 1200 x 630 picture of the athlete ---- */
const loadImg = (src) => new Promise((ok, fail) => {
  const im = new Image();
  im.crossOrigin = "anonymous";
  im.onload = () => ok(im);
  im.onerror = fail;
  im.src = src;
});

async function makeCard(a) {
  await Promise.all([document.fonts.load('48px "Press Start 2P"'), document.fonts.load("600 28px Inter")]).catch(() => {});
  const W = 1200, H = 630, c = document.createElement("canvas");
  c.width = W; c.height = H;
  const g = c.getContext("2d");
  const bg = g.createLinearGradient(0, 0, W, H);
  bg.addColorStop(0, "#0b1530"); bg.addColorStop(1, "#1d2f5c");
  g.fillStyle = bg; g.fillRect(0, 0, W, H);
  g.fillStyle = "#c4543c"; g.fillRect(0, H - 70, W, 50);      // the track
  g.fillStyle = "#388e3c"; g.fillRect(0, H - 20, W, 20);
  g.fillStyle = "#ffc828"; g.fillRect(0, 0, 14, H - 70);
  // the stickman in their gear
  const svg = new Blob([figure(a.gear || 0)], { type: "image/svg+xml" });
  const url = URL.createObjectURL(svg);
  try { g.drawImage(await loadImg(url), 50, 70, 360, 450); } catch { /* skip */ } finally { URL.revokeObjectURL(url); }
  // flag, name, nation
  try { g.drawImage(await loadImg(`https://cdn.jsdelivr.net/npm/flag-icons@7.2.3/flags/4x3/${a.cc}.svg`), 450, 70, 128, 96); } catch { /* skip */ }
  g.fillStyle = "#9aa7c7"; g.font = '16px "Press Start 2P"';
  g.fillText("STICKMAN DECATHLON", 600, 110);
  g.fillStyle = "#eef2ff"; g.font = "600 30px Inter";
  g.fillText(NATIONS[a.cc] || a.cc.toUpperCase(), 600, 150);
  g.fillStyle = "#ffc828"; g.font = '64px "Press Start 2P"';
  g.fillText(a.tag, 450, 260);
  // stats
  const tr = a.trophies || 0, got = TROPHIES.filter((_, i) => tr & (1 << i)).length;
  let medals = 0;
  const bests = [["deca", "DECATHLON"], ...EVENTS.map(([k, n]) => [k, n])].filter(([k]) => a.best[k] != null).map(([k, n]) => {
    const r = (data?.events?.[k]?.top || []).findIndex((x) => x.id === a.id);
    if (r >= 0 && r < 3) medals++;
    return { n, v: fmt(k, a.best[k]), r };
  }).sort((x, y) => (x.r < 0 ? 99 : x.r) - (y.r < 0 ? 99 : y.r));
  g.fillStyle = "#eef2ff"; g.font = "600 30px Inter";
  const stats = [`🏆 ${got}/${TROPHIES.length} trophies`, `🥇 ${medals} world medal${medals === 1 ? "" : "s"}`];
  if (a.streak) stats.push(`🔥 ${a.streak}-day streak`);
  if (a.weekly_wins) stats.push(`👑 ×${a.weekly_wins}`);
  // stats: one line if it fits, else two
  let line = "", y0 = 320;
  for (const st of stats) {
    const next = line ? `${line}    ${st}` : st;
    if (g.measureText(next).width > 700 && line) { g.fillText(line, 450, y0); y0 += 40; line = st; } else line = next;
  }
  g.fillText(line, 450, y0);
  g.font = "600 28px Inter";
  bests.slice(0, y0 > 320 ? 2 : 3).forEach((b, i) => {
    const y = y0 + 65 + i * 46;
    g.fillStyle = b.r === 0 ? "#ffc828" : "#d5ddf5";
    g.fillText(`${b.r >= 0 && b.r < 3 ? MEDAL[b.r] : "•"}  ${b.n}`, 450, y);
    g.textAlign = "right"; g.fillText(`${b.v}${b.r >= 0 ? `   #${b.r + 1}` : ""}`, 1150, y); g.textAlign = "left";
  });
  g.fillStyle = "#ffffff"; g.font = '14px "Press Start 2P"';
  g.fillText("1verysimple-lab.github.io/stickman-decathlon", 450, H - 38);
  return new Promise((ok) => c.toBlob(ok, "image/png"));
}

let card = null;   // { blob, file, url }

$("ath-card").addEventListener("click", async () => {
  const a = (data?.athletes || []).find((x) => x.id === athId);
  if (!a) return;
  const dlg = $("card-dlg");
  $("card-msg").textContent = "Making the picture…";
  $("card-img").removeAttribute("src");
  ["card-save", "card-copy", "card-send"].forEach((b) => ($(b).disabled = true));
  dlg.showModal();
  if (card) URL.revokeObjectURL(card.url);
  const blob = await makeCard(a);
  const file = new File([blob], `stickman-${a.tag.toLowerCase().replace(/\s+/g, "-")}.png`, { type: "image/png" });
  card = { blob, file, url: URL.createObjectURL(blob) };
  $("card-img").src = card.url;
  $("card-msg").textContent = `${a.tag}'s card. Save it, then post it wherever you like.`;
  $("card-copy").hidden = !(navigator.clipboard && window.ClipboardItem);
  $("card-send").hidden = !(navigator.canShare && navigator.canShare({ files: [file] }));
  ["card-save", "card-copy", "card-send"].forEach((b) => ($(b).disabled = false));
});

$("card-save").addEventListener("click", () => {
  if (!card) return;
  const link = document.createElement("a");
  link.href = card.url;
  link.download = card.file.name;
  link.click();
  $("card-msg").textContent = `✅ Saved as ${card.file.name} (in your Downloads).`;
});

$("card-copy").addEventListener("click", async () => {
  if (!card) return;
  try {
    await navigator.clipboard.write([new ClipboardItem({ "image/png": card.blob })]);
    $("card-msg").textContent = "✅ Picture copied! Paste it into a chat or post.";
  } catch {
    $("card-msg").textContent = "This browser won't copy pictures. Use Save picture instead.";
  }
});

$("card-send").addEventListener("click", async () => {
  if (!card) return;
  try {
    await navigator.share({ files: [card.file], text: `Stickman Decathlon: ${athUrl()}` });
  } catch { /* cancelled */ }
});

$("card-close").addEventListener("click", () => $("card-dlg").close());
$("card-dlg").addEventListener("click", (e) => { if (e.target === $("card-dlg")) $("card-dlg").close(); });

function route() {
  const m = location.hash.match(/^#athlete=(.+)$/);
  if (m) {
    athId = decodeURIComponent(m[1]);
    if (data) { show("athlete"); $("board").scrollIntoView(); }
  } else if (view === "athlete") {
    document.title = "Stickman Decathlon";
    show("athletes");
  }
}
window.addEventListener("hashchange", route);

/* ---- daily challenge ---- */
const TWIST_TEXT = { NONE: "normal rules", TURBO: "TURBO: everything 20% faster", MIRROR: "MIRROR: left and right swapped" };
const dailyFmt = (d, perf) => (d.unit === "PTS" ? `${Math.round(perf)} PTS` : `${perf.toFixed(2)} ${d.unit}`);
let resetAt = 0;

function countdown() {
  const s = Math.max(0, Math.round((resetAt - Date.now()) / 1000));
  return `${Math.floor(s / 3600)}h ${String(Math.floor((s % 3600) / 60)).padStart(2, "0")}m`;
}

function showBanner() {
  const d = data?.daily?.today;
  if (!d) return;
  const b = $("daily-banner");
  b.hidden = false;
  const lead = d.top[0] ? ` · leader ${flag(d.top[0].cc)}<b>${esc(d.top[0].tag)}</b> ${dailyFmt(d, d.top[0].perf)}` : " · no results yet";
  b.innerHTML = `<span class="k">TODAY'S CHALLENGE</span><span class="ev">${evName(d.ev)}${d.twist !== "NONE" ? ` <i>${d.twist}</i>` : ""}</span>` +
    `<span class="m">${lead} · next one in <b id="cd">${countdown()}</b></span>`;
}

function showToday() {
  const d = data?.daily?.today, y = data?.daily?.yesterday;
  if (!d) { $("today-rows").innerHTML = `<tr><td colspan="4" class="muted">No challenge info yet.</td></tr>`; return; }
  $("today-note").innerHTML = `<b>${evName(d.ev)}</b> · ${TWIST_TEXT[d.twist]} · 3 tries per athlete, best counts · next challenge in ${countdown()} (midnight UTC).`;
  $("today-rows").innerHTML = rowsOrEmpty(d.top, 4, (r, i) =>
    `<tr><td>${MEDAL[i] || i + 1}</td><td>${esc(r.tag)}</td><td>${nation(r.cc)}</td><td class="r">${dailyFmt(d, r.perf)}</td></tr>`);
  $("yday-what").textContent = y ? `${evName(y.ev)}${y.twist !== "NONE" ? " · " + y.twist : ""}` : "";
  // the weekly league
  const w = data?.weekly;
  if (w) {
    const dh = Math.max(0, Math.round(w.ends_in / 3600));
    $("week-note").textContent = `Every daily challenge gives points by place (10, 8, 6, 5, 4, 3, 2, then 1 for taking part). ` +
      `The week ends Sunday midnight UTC (in ${Math.floor(dh / 24)}d ${dh % 24}h).`;
    $("week-rows").innerHTML = rowsOrEmpty(w.table, 5, (r, i) =>
      `<tr><td>${MEDAL[i] || i + 1}</td><td>${athLink(r.id, r.tag)}</td><td>${nation(r.cc)}</td><td class="r">${r.days}</td><td class="r"><b>${r.points}</b></td></tr>`);
    const wk = (s) => new Date(s * 86400000).toLocaleDateString(undefined, { day: "numeric", month: "short" });
    $("champs").innerHTML = (w.champions || []).map((c) =>
      `<li><span>${wk(c.week)} · ${flag(c.cc)}${athLink(c.id, c.tag)}</span><span>${c.points} pts</span></li>`).join("") ||
      `<li class="muted">The first champion is crowned on Monday.</li>`;
  }
  $("yday").innerHTML = (y?.top || []).map((r, i) =>
    `<li><span>${MEDAL[i]} ${flag(r.cc)}${esc(r.tag)}</span><span>${dailyFmt(y, r.perf)}</span></li>`).join("") || `<li class="muted">nobody played</li>`;
}

$("daily-banner").addEventListener("click", () => show("today"));
setInterval(() => { const c = document.getElementById("cd"); if (c) c.textContent = countdown(); }, 30000);

function showOverview() {
  const cards = [["deca", "DECATHLON TOTAL"], ...EVENTS.map(([k, n]) => [k, n])].map(([k, name]) => {
    const e = data?.events?.[k];
    const top = e?.top || [];
    const head = top[0]
      ? `<div class="ov-rec"><span class="ov-mark">${fmt(k, top[0].perf)}</span><span>${nation(top[0].cc)} · <b>${esc(top[0].tag)}</b></span></div>`
      : `<div class="ov-rec muted">No record yet</div>`;
    const rest = top.slice(1, 3).map((r, i) =>
      `<li><span>${MEDAL[i + 1]} ${flag(r.cc)}${esc(r.tag)}</span><span>${fmt(k, r.perf)}</span></li>`).join("");
    return `<button class="ov-card${k === "deca" ? " deca" : ""}" data-go="${k}"><span class="n">${k === "deca" ? "ALL TEN" : "EVENT " + (EVENTS.findIndex((x) => x[0] === k) + 1)}</span>
      <h3>${name}</h3>${head}<ol>${rest}</ol></button>`;
  });
  $("ov-grid").innerHTML = cards.join("");
}

function showDeca() {
  const top = data?.events?.deca?.top || [];
  $("deca-rows").innerHTML = rowsOrEmpty(top, 4, (r, i) =>
    `<tr><td>${MEDAL[i] || i + 1}</td><td>${athLink(r.id, r.tag)}</td><td>${nation(r.cc)}</td><td class="r">${fmt("deca", r.perf)}</td></tr>`);
}

let athSort = "medals";
function showAthletes() {
  const list = [...(data?.athletes || [])];
  const SHORT = { "100m": "100 M", cycle: "CYCLE", shot: "SHOT", discus: "DISCUS", swim: "SWIM", dive: "DIVE",
    hammer: "HAMMER", javelin: "JAVELIN", archery: "ARCHERY", kayak: "KAYAK" };
  const cols = [["deca", "TOTAL"], ...EVENTS.map(([k]) => [k, SHORT[k] || k])];
  const medals = (a) => cols.reduce((m, [k]) => { const p = worldPlace(k, a); return m + (p >= 0 && p < 3 ? 3 - p : 0); }, 0);
  const better = (k, x, y) => {   // sort: missing marks last
    const lower = data?.events?.[k]?.lower ?? false;
    if (x == null) return 1;
    if (y == null) return -1;
    return lower ? x - y : y - x;
  };
  if (athSort === "medals") list.sort((a, b) => medals(b) - medals(a) || Object.keys(b.best).length - Object.keys(a.best).length);
  else list.sort((a, b) => better(athSort, a.best[athSort], b.best[athSort]));
  const head = `<thead><tr><th>Athlete</th>${cols.map(([k, n]) =>
    `<th class="r sort${athSort === k ? " on" : ""}" data-sort="${k}">${n}</th>`).join("")}<th class="r sort${athSort === "medals" ? " on" : ""}" data-sort="medals">MEDALS</th></tr></thead>`;
  const body = list.length ? list.map((a) => `<tr><td class="who">${flag(a.cc)}<b>${athLink(a.id, a.tag)}</b></td>${cols.map(([k]) => {
    const v = a.best[k];
    if (v == null) return `<td class="r muted">–</td>`;
    const p = worldPlace(k, a);
    return `<td class="r${p === 0 ? " gold" : ""}">${p >= 0 && p < 3 ? MEDAL[p] + " " : ""}${fmt(k, v).replace(" PTS", "").replace(/ [SM]$/, "")}</td>`;
  }).join("")}<td class="r">${medals(a) || ""}</td></tr>`).join("")
    : `<tr><td colspan="${cols.length + 2}" class="muted">No athletes yet.</td></tr>`;
  $("ath-table").innerHTML = head + `<tbody>${body}</tbody>`;
}
$("ath-table").addEventListener("click", (e) => {
  const k = e.target.closest("[data-sort]")?.dataset.sort;
  if (k) { athSort = k; showAthletes(); }
});

function showEvent(ev) {
  current = ev;
  const e = data?.events?.[ev];
  $("rows").innerHTML = rowsOrEmpty(e?.top || [], 4, (r, i) =>
    `<tr><td>${MEDAL[i] || i + 1}</td><td>${athLink(r.id, r.tag)}</td><td>${nation(r.cc)}</td><td class="r">${fmt(ev, r.perf)}</td></tr>`);
  const nations = [...(e?.nations || [])].sort((a, b) => (e.lower ? a.perf - b.perf : b.perf - a.perf));
  $("nations").innerHTML = nations.map((n) =>
    `<li><span>${nation(n.cc)}</span><span>${fmt(ev, n.perf)}</span></li>`).join("");
}

function show(v, ev) {
  view = v;
  if (ev) current = ev;
  for (const id of ["today", "overview", "deca", "athletes", "event", "athlete"]) $(`view-${id}`).hidden = id !== v;
  for (const b of $("tabs").children) b.setAttribute("aria-selected", b.dataset.view === v);
  for (const b of $("ev-tabs").children) b.setAttribute("aria-selected", v === "event" && b.dataset.ev === current);
  if (v === "athlete") showAthlete(athId);
  else if (v === "today") showToday();
  else if (v === "overview") showOverview();
  else if (v === "deca") showDeca();
  else if (v === "athletes") showAthletes();
  else showEvent(current);
}

$("tabs").innerHTML = [["today", "TODAY"], ["overview", "OVERVIEW"], ["deca", "DECATHLON"], ["athletes", "ATHLETES"]]
  .map(([v, n]) => `<button role="tab" data-view="${v}">${n}</button>`).join("");
$("ev-tabs").innerHTML = EVENTS.map(([key, name]) => `<button role="tab" data-ev="${key}">${name.replace(" THROW", "")}</button>`).join("");
$("tabs").addEventListener("click", (e) => { const v = e.target.closest("[data-view]")?.dataset.view; if (v) show(v); });
$("ev-tabs").addEventListener("click", (e) => { const k = e.target.closest("[data-ev]")?.dataset.ev; if (k) show("event", k); });
$("ov-grid").addEventListener("click", (e) => {
  const k = e.target.closest("[data-go]")?.dataset.go;
  if (k) show(k === "deca" ? "deca" : "event", k === "deca" ? undefined : k);
});

const api = (window.SD_CONFIG && window.SD_CONFIG.api) || "";
if (!api) {
  $("board-note").textContent = "The online leaderboard is being set up. Records will appear here once the server is live.";
  show(view);
} else {
  fetch(`${api}/v1/board`).then((r) => r.json()).then((d) => {
    data = d;
    resetAt = Date.now() + (d.daily?.resets_in || 0) * 1000;
    showBanner();
    route();
    const n = (d.athletes || []).length;
    const when = new Date(d.updated * 1000).toLocaleString();
    $("board-note").textContent = `Live from every Mosaico that has synced · ${n} athlete${n === 1 ? "" : "s"} · updated ${when}`;
    show(view);
  }).catch(() => {
    $("board-note").textContent = "Couldn't reach the leaderboard right now. Try again in a minute.";
    show(view);
  });
}
