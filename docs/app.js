// Stickman Decathlon site: event cards + live leaderboard.
const EVENTS = [
  ["100m", "100 M DASH", "Shake the board as fast as you can. Stay still on SET."],
  ["cycle", "CYCLING 750 M", "Tilt-pedal the straights, lean through the bends."],
  ["shot", "SHOT PUT", "Tilt to aim, then one hard push."],
  ["discus", "DISCUS", "Shake to spin up, punch on the buzz."],
  ["swim", "SWIM 200 M", "Tilt your cap around the pool, keep off the walls."],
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

let data = null, current = "100m";

function fmt(ev, perf) {
  const unit = data?.events?.[ev]?.unit || "";
  return unit === "PTS" ? `${Math.round(perf)} PTS` : `${perf.toFixed(2)} ${unit}`;
}

function showEvent(ev) {
  current = ev;
  for (const b of $("tabs").children) b.setAttribute("aria-selected", b.dataset.ev === ev);
  const e = data?.events?.[ev];
  if (!e || !e.top.length) {
    $("rows").innerHTML = `<tr><td colspan="4" class="muted">No records yet. Be the first to sync!</td></tr>`;
    $("nations").innerHTML = "";
    return;
  }
  $("rows").innerHTML = e.top.map((r, i) =>
    `<tr><td>${i + 1}</td><td>${esc(r.tag)}</td><td>${flag(r.cc)}${esc(NATIONS[r.cc] || r.cc)}</td><td class="r">${fmt(ev, r.perf)}</td></tr>`).join("");
  const nations = [...e.nations].sort((a, b) => (e.lower ? a.perf - b.perf : b.perf - a.perf));
  $("nations").innerHTML = nations.map((n) =>
    `<li><span>${flag(n.cc)}${esc(NATIONS[n.cc] || n.cc)}</span><span>${fmt(ev, n.perf)}</span></li>`).join("");
}

$("tabs").innerHTML = EVENTS.map(([key, name]) => `<button data-ev="${key}">${name.replace(" THROW", "")}</button>`).join("");
$("tabs").addEventListener("click", (e) => { if (e.target.dataset.ev) showEvent(e.target.dataset.ev); });

const api = (window.SD_CONFIG && window.SD_CONFIG.api) || "";
if (!api) {
  $("board-note").textContent = "The online leaderboard is being set up. Records will appear here once the server is live.";
  showEvent(current);
} else {
  fetch(`${api}/v1/board`).then((r) => r.json()).then((d) => {
    data = d;
    const when = new Date(d.updated * 1000).toLocaleString();
    $("board-note").textContent = `Live from every Mosaico that has synced · updated ${when}`;
    showEvent(current);
  }).catch(() => {
    $("board-note").textContent = "Couldn't reach the leaderboard right now. Try again in a minute.";
    showEvent(current);
  });
}
