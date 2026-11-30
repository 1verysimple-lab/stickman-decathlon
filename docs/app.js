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

$("event-grid").innerHTML = EVENTS.map(([, name, how], i) =>
  `<div class="card"><span class="n">EVENT ${i + 1}</span><h3>${name}</h3><p>${how}</p></div>`).join("");

fetch("firmware/version.json").then((r) => r.json())
  .then((v) => { $("fw-version").textContent = `Firmware ${v.version} · ${(v.app_bytes / 1048576).toFixed(1)} MB`; })
  .catch(() => {});

let data = null, view = "overview", current = "100m";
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
    `<tr><td>${MEDAL[i] || i + 1}</td><td>${esc(r.tag)}</td><td>${nation(r.cc)}</td><td class="r">${fmt("deca", r.perf)}</td></tr>`);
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
  const body = list.length ? list.map((a) => `<tr><td class="who">${flag(a.cc)}<b>${esc(a.tag)}</b></td>${cols.map(([k]) => {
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
    `<tr><td>${MEDAL[i] || i + 1}</td><td>${esc(r.tag)}</td><td>${nation(r.cc)}</td><td class="r">${fmt(ev, r.perf)}</td></tr>`);
  const nations = [...(e?.nations || [])].sort((a, b) => (e.lower ? a.perf - b.perf : b.perf - a.perf));
  $("nations").innerHTML = nations.map((n) =>
    `<li><span>${nation(n.cc)}</span><span>${fmt(ev, n.perf)}</span></li>`).join("");
}

function show(v, ev) {
  view = v;
  if (ev) current = ev;
  for (const id of ["today", "overview", "deca", "athletes", "event"]) $(`view-${id}`).hidden = id !== v;
  for (const b of $("tabs").children) b.setAttribute("aria-selected", b.dataset.view === v);
  for (const b of $("ev-tabs").children) b.setAttribute("aria-selected", v === "event" && b.dataset.ev === current);
  if (v === "today") showToday();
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
    const n = (d.athletes || []).length;
    const when = new Date(d.updated * 1000).toLocaleString();
    $("board-note").textContent = `Live from every Mosaico that has synced · ${n} athlete${n === 1 ? "" : "s"} · updated ${when}`;
    show(view);
  }).catch(() => {
    $("board-note").textContent = "Couldn't reach the leaderboard right now. Try again in a minute.";
    show(view);
  });
}
