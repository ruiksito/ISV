// ISV · Monitor de vibraciones — app web (versión 2)
// Lee de Firebase Realtime Database:
//   <MAQUINA_PATH>/vivo        promedio móvil, cada ≈ 3 s (ESP32 con ISV_firebase_v2)
//   <MAQUINA_PATH>/ultima      última medición completa (también versiones anteriores del ESP32)
//   <MAQUINA_PATH>/espectro    espectro por bandas de 10 Hz de la última medición
//   <MAQUINA_PATH>/mediciones  historial (solo se descargan las últimas HISTORIAL_MAX)
import * as CFG from "./firebase-config.js";

const FIREBASE_VERSION = "11.0.0";
const FIREBASE_CDN = `https://www.gstatic.com/firebasejs/${FIREBASE_VERSION}`;

const COLORS = { x: "#1aa9b8", y: "#86ad1f", z: "#b77af2", radial: "#eaf5f5", live: "#54f4e8", ok: "#3fd08b", warn: "#f2b33d", crit: "#ff5c7a" };
const AXES = ["X", "Y", "Z"];
const GAP_MS = 5 * 60 * 1000;           // corte de línea entre mediciones separadas por más de 5 min
const SESSION_GAP_MS = 15 * 60 * 1000;  // una "sesión" termina tras 15 min sin datos
const LIVE_MAX = 200;                   // puntos en vivo guardados en el navegador
const STALE_MS = 20000;                 // sin datos nuevos por más de 20 s = retrasado

const $ = (selector) => document.querySelector(selector);
const el = {
  badge: $("#connection-badge"), badgeLabel: $("#connection-label"),
  exportBtn: $("#export-button"), logoutBtn: $("#logout-button"),
  demoBanner: $("#demo-banner"), subtitle: $("#machine-subtitle"), title: $("#page-title"),
  age: $("#updated-age"), time: $("#updated-time"),
  statusCard: $("#status-card"), source: $("#source-chip"), radial: $("#radial-value"),
  zoneChip: $("#zone-chip"), zoneText: $("#zone-text"), zoneAction: $("#zone-action"), isoMarker: $("#iso-marker"),
  v: [$("#vx-value"), $("#vy-value"), $("#vz-value")], f: [$("#fx-value"), $("#fy-value"), $("#fz-value")],
  bars: [$("#bar-x"), $("#bar-y"), $("#bar-z")], axialNote: $("#axial-note"),
  trendCard: $("#trend-card"), delta: $("#delta-value"), deltaFill: $("#delta-fill"), deltaNote: $("#delta-note"), baselineHint: $("#baseline-hint"),
  interval: $("#interval-value"), fs: $("#fs-value"), overflow: $("#overflow-value"), count: $("#count-value"),
  validity: $("#validity-indicator"), validityLabel: $("#validity-label"),
  trendEmpty: $("#trend-empty"), spectrumEmpty: $("#spectrum-empty"),
  historyBody: $("#history-body"), historyCount: $("#history-count"), sourceLabel: $("#source-label"),
  loginOverlay: $("#login-overlay"), loginForm: $("#login-form"), loginEmail: $("#login-email"), loginPass: $("#login-pass"),
  loginError: $("#login-error"), loginSubmit: $("#login-submit"), demoBtn: $("#demo-button"), toast: $("#toast")
};

const state = {
  latest: null, latestSource: "", lastArrival: 0, arrivals: [],
  history: new Map(), historySorted: [], historyDirty: false, newestKey: null,
  live: [], spectrum: null,
  range: "sesion", scale: "ajustada", fmax: 1000,
  online: null, demo: false, permissionDenied: false
};

let fb = null;          // módulos de Firebase cargados
let db = null, auth = null;
let unsubscribers = [];
let charts = {};
let renderQueued = false;
let demoTimer = null;

// ---------------------------------------------------------------- formato
const nf = (digits) => new Intl.NumberFormat("es-CL", { minimumFractionDigits: digits, maximumFractionDigits: digits });
const NF3 = nf(3), NF2 = nf(2), NF1 = nf(1), NF0 = nf(0);
const fmt = (value, f = NF3) => (Number.isFinite(value) ? f.format(value) : "—");
const timeFmt = new Intl.DateTimeFormat("es-CL", { hour: "2-digit", minute: "2-digit", hourCycle: "h23" });
const timeFmtSec = new Intl.DateTimeFormat("es-CL", { hour: "2-digit", minute: "2-digit", second: "2-digit", hourCycle: "h23" });
const dateTimeFmt = new Intl.DateTimeFormat("es-CL", { day: "2-digit", month: "2-digit", hour: "2-digit", minute: "2-digit", hourCycle: "h23" });

function zoneOf(v) {
  if (!Number.isFinite(v)) return null;
  if (v <= CFG.LIMITES.AB) return "A";
  if (v <= CFG.LIMITES.BC) return "B";
  if (v <= CFG.LIMITES.CD) return "C";
  return "D";
}
const ZONE_INFO = {
  A: { text: "Zona A · Buena", action: "Operación normal. Seguir con la medición periódica." },
  B: { text: "Zona B · Aceptable", action: "Operación sin restricción. Vigilar la tendencia respecto de la línea base." },
  C: { text: "Zona C · Insatisfactoria", action: "Solicitar diagnóstico especializado y planificar la intervención." },
  D: { text: "Zona D · Inaceptable", action: "Riesgo de daño: detener el torno y revisar antes de seguir operando." }
};

function ageText(ms) {
  if (!Number.isFinite(ms)) return "—";
  const s = Math.max(0, Math.round(ms / 1000));
  if (s < 60) return `hace ${s} s`;
  const m = Math.round(s / 60);
  if (m < 60) return `hace ${m} min`;
  const h = Math.round(m / 60);
  if (h < 48) return `hace ${h} h`;
  return `hace ${Math.round(h / 24)} días`;
}

// ---------------------------------------------------------------- datos
function keyToTime(key) {
  return /^\d{13}$/.test(key) ? Number(key) : NaN;
}

function normalize(raw, key = "") {
  if (!raw || typeof raw !== "object") return null;
  const num = (v) => (v === null || v === undefined || v === "" ? NaN : Number(v));
  let t = num(raw.t);
  if (!Number.isFinite(t) || t < 1.6e12) t = keyToTime(key);
  if (!Number.isFinite(t) && typeof raw.fecha === "string") {
    const parsed = Date.parse(raw.fecha.replace(" ", "T"));
    if (Number.isFinite(parsed)) t = parsed;
  }
  const m = {
    key, t, fecha: typeof raw.fecha === "string" ? raw.fecha : "",
    n: num(raw.n), fs: num(raw.fs_Hz), desbordes: num(raw.desbordes),
    v: [num(raw.vX), num(raw.vY), num(raw.vZ)], f: [num(raw.fX), num(raw.fY), num(raw.fZ)],
    radial: num(raw.v_radial), valida: raw.valida !== false,
    ejeAxial: typeof raw.eje_axial === "string" ? raw.eje_axial : "X"
  };
  m.zona = typeof raw.zona === "string" && raw.zona ? raw.zona : zoneOf(m.radial);
  m.ejeRadial = radialAxisIndex(m);
  return m;
}

// Índice del eje radial que define la clasificación (el mayor de los dos no axiales)
function radialAxisIndex(m) {
  const ax = AXES.indexOf(m.ejeAxial);
  let best = -1;
  for (let i = 0; i < 3; i++) if (i !== ax && (best < 0 || m.v[i] > m.v[best])) best = i;
  return best;
}

function sortedHistory() {
  if (state.historyDirty) {
    state.historySorted = [...state.history.values()].filter((m) => Number.isFinite(m.t)).sort((a, b) => a.t - b.t);
    state.historyDirty = false;
  }
  return state.historySorted;
}

function setLatest(measurement, source) {
  if (!measurement) return;
  // No retroceder: si llega una medición más antigua que la mostrada, se ignora
  if (state.latest && Number.isFinite(state.latest.t) && Number.isFinite(measurement.t) && measurement.t < state.latest.t) return;
  const now = Date.now();
  if (state.lastArrival) {
    state.arrivals.push(now - state.lastArrival);
    if (state.arrivals.length > 8) state.arrivals.shift();
  }
  state.lastArrival = now;
  state.latest = measurement;
  state.latestSource = source;
  if (source === "vivo") {
    const last = state.live[state.live.length - 1];
    if (!last || last.t !== measurement.t) {
      state.live.push({ t: measurement.t, radial: measurement.radial });
      if (state.live.length > LIVE_MAX) state.live.shift();
    }
  }
  queueRender();
}

function addHistory(key, raw) {
  const m = normalize(raw, key);
  if (!m) return;
  state.history.set(key, m);
  state.historyDirty = true;
  if (!state.newestKey || key > state.newestKey) state.newestKey = key;
  queueRender();
}

// ---------------------------------------------------------------- render
function queueRender() {
  if (renderQueued) return;
  renderQueued = true;
  requestAnimationFrame(() => {
    renderQueued = false;
    renderCards();
    renderTrend();
    renderFrequency();
    renderTable();
  });
}

function renderCards() {
  const m = state.latest;
  const history = sortedHistory();
  el.count.textContent = history.length ? NF0.format(history.length) : "—";
  if (!m) return;

  const zone = m.zona || zoneOf(m.radial);
  el.statusCard.dataset.zone = zone || "none";
  el.radial.textContent = fmt(m.radial);
  el.zoneChip.textContent = zone || "—";
  el.zoneText.textContent = zone ? ZONE_INFO[zone].text : "Sin clasificación";
  el.zoneAction.textContent = m.valida ? (zone ? ZONE_INFO[zone].action : "") : "Medición no válida: se perdieron muestras. Esperar la siguiente.";
  el.source.textContent = state.latestSource === "vivo" ? "EN VIVO · 4 BLOQUES" : state.latestSource === "ultima" ? "MEDICIÓN COMPLETA" : state.latestSource.toUpperCase();
  const pos = Math.min(Math.max(m.radial / 6, 0), 1) * 100;
  el.isoMarker.style.left = `${pos}%`;
  el.isoMarker.style.opacity = Number.isFinite(m.radial) ? "1" : "0";

  const axial = AXES.indexOf(m.ejeAxial);
  document.querySelectorAll(".axis-row").forEach((row, i) => row.classList.toggle("is-axial", i === axial));
  el.axialNote.textContent = `eje axial ${m.ejeAxial || "—"}`;
  for (let i = 0; i < 3; i++) {
    el.v[i].textContent = fmt(m.v[i]);
    el.f[i].textContent = Number.isFinite(m.f[i]) ? `${NF1.format(m.f[i])} Hz` : "— Hz";
    el.bars[i].style.width = `${Math.min(Math.max(m.v[i] / CFG.LIMITES.CD, 0), 1) * 100}%`;
  }

  // Tendencia respecto de la línea base
  const base = CFG.LINEA_BASE_MM_S;
  if (Number.isFinite(base)) {
    const delta = m.radial - base;
    const alert = delta > CFG.ALERTA_TENDENCIA_MM_S;
    el.trendCard.dataset.alert = String(alert);
    el.delta.textContent = Number.isFinite(delta) ? `${delta >= 0 ? "+" : "−"}${NF3.format(Math.abs(delta))}` : "—";
    el.baselineHint.textContent = `base ${NF3.format(base)}`;
    // escala de la barra: −0,45 … +0,45 mm/s con el centro en 0; el límite de alerta marcado a la derecha
    const span = CFG.ALERTA_TENDENCIA_MM_S / 0.75;
    const frac = Math.max(-1, Math.min(1, (Number.isFinite(delta) ? delta : 0) / span)) / 2;
    el.deltaFill.style.left = frac >= 0 ? "50%" : `${50 + frac * 100}%`;
    el.deltaFill.style.width = `${Math.abs(frac) * 100}%`;
    el.deltaNote.textContent = alert
      ? `Alerta por tendencia: subió más de ${NF2.format(CFG.ALERTA_TENDENCIA_MM_S)} mm/s sobre la línea base`
      : `Sin alerta (límite +${NF2.format(CFG.ALERTA_TENDENCIA_MM_S)} mm/s = 25 % de B/C)`;
  } else {
    el.baselineHint.textContent = "sin línea base";
    el.deltaNote.textContent = "Define LINEA_BASE_MM_S en firebase-config.js";
  }

  el.fs.textContent = Number.isFinite(m.fs) ? `${NF0.format(m.fs)} Hz` : "—";
  el.overflow.textContent = Number.isFinite(m.desbordes) ? NF0.format(m.desbordes) : "—";
  el.validity.dataset.valid = String(m.valida);
  el.validityLabel.textContent = m.valida ? "Medición válida · sin muestras perdidas" : "Medición no válida · se perdieron muestras";
  const avg = state.arrivals.length ? state.arrivals.reduce((a, b) => a + b, 0) / state.arrivals.length : NaN;
  el.interval.textContent = Number.isFinite(avg) ? `${NF1.format(avg / 1000)} s` : "—";
  updateFreshness();
}

function updateFreshness() {
  if (state.demo) {
    el.badge.dataset.state = "demo";
    el.badgeLabel.textContent = "Demostración";
  }
  const m = state.latest;
  if (!m) { el.age.textContent = "—"; return; }
  const ref = Number.isFinite(m.t) ? m.t : state.lastArrival;
  const age = Date.now() - ref;
  el.age.textContent = ageText(age);
  el.time.textContent = Number.isFinite(m.t) ? `${dateTimeFmt.format(new Date(m.t))} · medición ${Number.isFinite(m.n) ? m.n : "—"}` : m.fecha;
  if (state.demo) return;
  if (state.online === false) { setBadge("error", "Sin conexión"); return; }
  if (state.permissionDenied) { setBadge("error", "Sin permiso"); return; }
  if (age < STALE_MS) setBadge("connected", "En vivo");
  else if (age < 3 * 60 * 1000) setBadge("stale", "Retrasado");
  else setBadge("stale", "ISV sin enviar");
}

function setBadge(stateName, label) {
  if (el.badge.dataset.state !== stateName) el.badge.dataset.state = stateName;
  if (el.badgeLabel.textContent !== label) el.badgeLabel.textContent = label;
}

// Datos del rango elegido, con cortes (null) donde hubo pausas largas
function rangeData() {
  const all = sortedHistory();
  if (!all.length) return [];
  const lastT = all[all.length - 1].t;
  let from = -Infinity;
  if (state.range === "1h") from = lastT - 3600e3;
  else if (state.range === "24h") from = lastT - 24 * 3600e3;
  else if (state.range === "sesion") {
    let i = all.length - 1;
    while (i > 0 && all[i].t - all[i - 1].t < SESSION_GAP_MS) i--;
    from = all[i].t;
  }
  return all.filter((m) => m.t >= from);
}

function withGaps(points) {
  const out = [];
  for (let i = 0; i < points.length; i++) {
    if (i > 0 && points[i].x - points[i - 1].x > GAP_MS) out.push({ x: (points[i].x + points[i - 1].x) / 2, y: null });
    out.push(points[i]);
  }
  return out;
}

function renderTrend() {
  const chart = charts.trend;
  if (!chart) return;
  const data = rangeData();
  el.trendEmpty.hidden = data.length > 0 || state.live.length > 0;
  const series = [
    data.map((m) => ({ x: m.t, y: m.radial })),
    data.map((m) => ({ x: m.t, y: m.v[0] })),
    data.map((m) => ({ x: m.t, y: m.v[1] })),
    data.map((m) => ({ x: m.t, y: m.v[2] }))
  ].map(withGaps);
  const from = data.length ? data[0].t : -Infinity;
  const live = state.live.filter((p) => p.t >= from).map((p) => ({ x: p.t, y: p.radial }));
  series.push(withGaps(live));
  series.forEach((points, i) => { chart.data.datasets[i].data = points; });

  const ys = series.flat().map((p) => p.y).filter(Number.isFinite);
  const maxY = ys.length ? Math.max(...ys) : 1;
  const base = CFG.LINEA_BASE_MM_S;
  const alertLine = Number.isFinite(base) ? base + CFG.ALERTA_TENDENCIA_MM_S : NaN;
  chart.options.scales.y.max = state.scale === "iso" ? 6 : niceMax(Math.max(maxY * 1.2, Number.isFinite(alertLine) ? alertLine * 1.08 : 0, 1));
  const xs = series.flat().map((p) => p.x).filter(Number.isFinite);
  const span = xs.length ? Math.max(...xs) - Math.min(...xs) : 0;
  chart.options.scales.x.ticks.callback = (value) => (span > 20 * 3600e3 ? dateTimeFmt : span < 10 * 60e3 ? timeFmtSec : timeFmt).format(new Date(value));
  chart.options.plugins.isvGuides.yLines = Number.isFinite(base)
    ? [{ value: base, label: `línea base ${NF2.format(base)}`, color: "rgba(234,245,245,0.55)", dash: [2, 4] },
       { value: alertLine, label: `alerta tendencia ${NF2.format(alertLine)}`, color: COLORS.warn, dash: [6, 4] }]
    : [];
  chart.update("none");
}

function niceMax(v) {
  const steps = [0.5, 1, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 10, 15, 20];
  return steps.find((s) => s >= v) || Math.ceil(v);
}

function renderFrequency() {
  const chart = charts.freq;
  if (!chart) return;
  const data = rangeData();
  for (let i = 0; i < 3; i++) chart.data.datasets[i].data = data.filter((m) => Number.isFinite(m.f[i])).map((m) => ({ x: m.t, y: m.f[i], v: m.v[i] }));
  const xs = data.map((m) => m.t);
  const span = xs.length ? xs[xs.length - 1] - xs[0] : 0;
  chart.options.scales.x.ticks.callback = (value) => (span > 20 * 3600e3 ? dateTimeFmt : span < 10 * 60e3 ? timeFmtSec : timeFmt).format(new Date(value));
  chart.update("none");
}

function renderSpectrum() {
  const chart = charts.spectrum;
  const s = state.spectrum;
  el.spectrumEmpty.hidden = Boolean(s);
  if (!chart || !s) return;
  const f0 = Number(s.f0) || 10, df = Number(s.df) || 10;
  ["x", "y", "z"].forEach((axis, i) => {
    const values = Array.isArray(s[axis]) ? s[axis] : [];
    chart.data.datasets[i].data = values.map((v, b) => ({ x: f0 + df * b + df / 2, y: Number(v), f1: f0 + df * b, f2: f0 + df * (b + 1) }));
  });
  chart.options.scales.x.max = state.fmax;
  const visibleMax = Math.max(0.05, ...chart.data.datasets.flatMap((d) => d.data.filter((p) => p.x <= state.fmax).map((p) => p.y)).filter(Number.isFinite));
  chart.options.scales.y.max = niceMax(visibleMax * 1.15);
  chart.update("none");
}

function renderTable() {
  const all = sortedHistory();
  el.historyCount.textContent = `${NF0.format(all.length)} ${all.length === 1 ? "registro" : "registros"} cargados`;
  const recent = all.slice(-12).reverse();
  const frag = document.createDocumentFragment();
  if (!recent.length) {
    const row = document.createElement("tr");
    row.className = "empty-row";
    row.innerHTML = '<td colspan="8">Esperando mediciones del ISV…</td>';
    frag.append(row);
  }
  for (const m of recent) {
    const row = document.createElement("tr");
    if (m.key === state.newestKey && Date.now() - state.lastArrival < 4000) row.className = "is-new";
    const cells = [
      Number.isFinite(m.t) ? dateTimeFmt.format(new Date(m.t)) : m.fecha,
      null,
      fmt(m.radial), fmt(m.v[0]), fmt(m.v[1]), fmt(m.v[2]),
      m.ejeRadial >= 0 && Number.isFinite(m.f[m.ejeRadial]) ? `${NF1.format(m.f[m.ejeRadial])} (${AXES[m.ejeRadial]})` : "—"
    ];
    cells.forEach((value, i) => {
      const td = document.createElement("td");
      if (i === 1) {
        const pill = document.createElement("span");
        pill.className = "zone-pill";
        pill.dataset.zone = m.zona || "";
        pill.textContent = m.zona || "—";
        td.append(pill);
      } else td.textContent = value;
      row.append(td);
    });
    const td = document.createElement("td");
    const status = document.createElement("span");
    status.className = `table-status${m.valida ? "" : " invalid"}`;
    status.textContent = m.valida ? "Válida" : "No válida";
    td.append(status);
    row.append(td);
    frag.append(row);
  }
  el.historyBody.replaceChildren(frag);
}

// ---------------------------------------------------------------- gráficos
// Complemento propio: bandas de zonas ISO, líneas horizontales y verticales de referencia
const guidesPlugin = {
  id: "isvGuides",
  beforeDatasetsDraw(chart, _args, opts) {
    const { ctx, chartArea: area, scales } = chart;
    if (!area) return;
    ctx.save();
    for (const band of opts.bands || []) {
      const top = scales.y.getPixelForValue(Math.min(band.to, scales.y.max));
      const bottom = scales.y.getPixelForValue(Math.max(band.from, scales.y.min));
      if (bottom <= area.top || top >= area.bottom) continue;
      ctx.fillStyle = band.color;
      ctx.fillRect(area.left, Math.max(top, area.top), area.right - area.left, Math.min(bottom, area.bottom) - Math.max(top, area.top));
      if (band.label && top > area.top - 1) {
        ctx.fillStyle = band.labelColor || "rgba(200,215,218,0.55)";
        ctx.font = "500 9px 'DM Mono', monospace";
        ctx.textAlign = "right";
        ctx.fillText(band.label, area.right - 6, Math.max(top, area.top) + 12);
      }
    }
    const drawH = (line) => {
      if (!Number.isFinite(line.value) || line.value > scales.y.max || line.value < scales.y.min) return;
      const y = scales.y.getPixelForValue(line.value);
      ctx.strokeStyle = line.color; ctx.lineWidth = 1; ctx.setLineDash(line.dash || []);
      ctx.beginPath(); ctx.moveTo(area.left, y); ctx.lineTo(area.right, y); ctx.stroke();
      ctx.setLineDash([]);
      if (line.label) { ctx.fillStyle = line.color; ctx.font = "9px 'DM Mono', monospace"; ctx.textAlign = "left"; ctx.fillText(line.label, area.left + 6, y - 4); }
    };
    (opts.limits || []).forEach(drawH);
    (opts.yLines || []).forEach(drawH);
    for (const line of opts.xLines || []) {
      if (line.value < scales.x.min || line.value > scales.x.max) continue;
      const x = scales.x.getPixelForValue(line.value);
      ctx.strokeStyle = line.color; ctx.lineWidth = 1; ctx.setLineDash(line.dash || [3, 3]);
      ctx.beginPath(); ctx.moveTo(x, area.top); ctx.lineTo(x, area.bottom); ctx.stroke();
      ctx.setLineDash([]);
      ctx.fillStyle = line.color; ctx.font = "9px 'DM Mono', monospace"; ctx.textAlign = "left";
      ctx.fillText(line.label, x + 3, area.top + 10);
    }
    ctx.restore();
  }
};

function baseOptions() {
  return {
    responsive: true,
    maintainAspectRatio: false,
    animation: false,
    parsing: false,
    normalized: true,
    interaction: { intersect: false, mode: "nearest", axis: "x" },
    plugins: {
      legend: { display: false },
      tooltip: {
        backgroundColor: "#0d1822", borderColor: "#27515a", borderWidth: 1,
        titleColor: "#ecffff", bodyColor: "#c6d9dc", padding: 10,
        titleFont: { family: "DM Mono", size: 10 }, bodyFont: { family: "DM Mono", size: 11 }
      },
      isvGuides: {}
    },
    scales: {
      x: {
        type: "linear",
        grid: { color: "rgba(100,177,183,0.07)", drawTicks: false },
        border: { display: false },
        ticks: { color: "#8299a1", maxTicksLimit: 7, maxRotation: 0, padding: 6, font: { family: "DM Mono", size: 9 } }
      },
      y: {
        min: 0,
        grid: { color: "rgba(100,177,183,0.08)", drawTicks: false },
        border: { display: false },
        ticks: { color: "#8299a1", maxTicksLimit: 6, padding: 8, font: { family: "DM Mono", size: 9 }, callback: (v) => NF2.format(v) }
      }
    }
  };
}

function createCharts() {
  if (typeof Chart === "undefined") { showToast("No se pudo cargar Chart.js: revisa la conexión a internet."); return; }
  Chart.register(guidesPlugin);
  Chart.defaults.font.family = "'Space Grotesk', 'Segoe UI', sans-serif";

  // 1) Tendencia
  const trendOpts = baseOptions();
  trendOpts.plugins.isvGuides = {
    bands: [
      { from: 0, to: CFG.LIMITES.AB, color: "rgba(63,208,139,0.07)", label: "A" },
      { from: CFG.LIMITES.AB, to: CFG.LIMITES.BC, color: "rgba(63,208,139,0.035)", label: "B" },
      { from: CFG.LIMITES.BC, to: CFG.LIMITES.CD, color: "rgba(242,179,61,0.07)", label: "C", labelColor: "rgba(242,179,61,0.8)" },
      { from: CFG.LIMITES.CD, to: 100, color: "rgba(255,92,122,0.08)", label: "D", labelColor: "rgba(255,92,122,0.85)" }
    ],
    limits: [
      { value: CFG.LIMITES.AB, color: "rgba(63,208,139,0.55)", dash: [1, 3] },
      { value: CFG.LIMITES.BC, color: "rgba(242,179,61,0.6)", dash: [1, 3] },
      { value: CFG.LIMITES.CD, color: "rgba(255,92,122,0.7)", dash: [1, 3] }
    ],
    yLines: []
  };
  trendOpts.plugins.tooltip.callbacks = {
    title: (items) => (items.length ? timeFmtSec.format(new Date(items[0].parsed.x)) : ""),
    label: (item) => ` ${item.dataset.label}: ${fmt(item.parsed.y)} mm/s`
  };
  trendOpts.interaction = { intersect: false, mode: "index" };
  const line = (label, color, width, extra = {}) => ({ label, data: [], borderColor: color, backgroundColor: color, borderWidth: width, pointRadius: 0, pointHoverRadius: 4, tension: 0.25, spanGaps: false, ...extra });
  charts.trend = new Chart($("#trend-chart"), {
    type: "line",
    data: { datasets: [
      line("V radial", COLORS.radial, 2.5),
      line("Eje X", COLORS.x, 1.5),
      line("Eje Y", COLORS.y, 1.5),
      line("Eje Z", COLORS.z, 1.5),
      line("En vivo", COLORS.live, 1.5, { borderDash: [4, 3], tension: 0, pointRadius: 0 })
    ] },
    options: trendOpts
  });

  // 2) Espectro
  const specOpts = baseOptions();
  specOpts.scales.x.min = 0;
  specOpts.scales.x.max = 1000;
  specOpts.scales.x.ticks.callback = (v) => `${NF0.format(v)}`;
  specOpts.scales.x.title = { display: true, text: "Hz", color: "#596c77", font: { family: "DM Mono", size: 9 } };
  const rpmHz = CFG.RPM_MOTOR / 60;
  specOpts.plugins.isvGuides = {
    xLines: [1, 2, 3].map((k) => ({ value: k * rpmHz, label: `${k}x`, color: "rgba(234,245,245,0.45)" }))
      .concat([{ value: 100, label: "100", color: "rgba(242,179,61,0.35)", dash: [2, 4] }])
  };
  specOpts.plugins.tooltip.callbacks = {
    title: (items) => (items.length ? `Banda ${NF0.format(items[0].raw.f1)}–${NF0.format(items[0].raw.f2)} Hz` : ""),
    label: (item) => ` ${item.dataset.label}: ${fmt(item.parsed.y)} mm/s`
  };
  specOpts.interaction = { intersect: false, mode: "index" };
  const step = (label, color) => ({ label, data: [], borderColor: color, backgroundColor: color, borderWidth: 1.5, pointRadius: 0, pointHoverRadius: 3, stepped: "middle" });
  charts.spectrum = new Chart($("#spectrum-chart"), {
    type: "line",
    data: { datasets: [step("Eje X", COLORS.x), step("Eje Y", COLORS.y), step("Eje Z", COLORS.z)] },
    options: specOpts
  });

  // 3) Frecuencia dominante
  const freqOpts = baseOptions();
  freqOpts.scales.y.max = 1000;
  freqOpts.scales.y.ticks.callback = (v) => NF0.format(v);
  freqOpts.plugins.isvGuides = { yLines: [{ value: rpmHz, label: `1x motor ${NF1.format(rpmHz)} Hz`, color: "rgba(234,245,245,0.45)", dash: [3, 3] }] };
  freqOpts.plugins.tooltip.callbacks = {
    title: (items) => (items.length ? timeFmtSec.format(new Date(items[0].parsed.x)) : ""),
    label: (item) => ` ${item.dataset.label}: ${NF1.format(item.parsed.y)} Hz (${fmt(item.raw.v)} mm/s)`
  };
  freqOpts.interaction = { intersect: true, mode: "nearest" };
  const dots = (label, color) => ({ label, data: [], borderColor: "#0e1620", backgroundColor: color, borderWidth: 1, pointRadius: 4, pointHoverRadius: 6 });
  charts.freq = new Chart($("#frequency-chart"), {
    type: "scatter",
    data: { datasets: [dots("Eje X", COLORS.x), dots("Eje Y", COLORS.y), dots("Eje Z", COLORS.z)] },
    options: freqOpts
  });
}

function bindControls() {
  const toggleGroup = (selector, attr, apply) => {
    document.querySelectorAll(selector).forEach((button) => {
      button.addEventListener("click", () => {
        document.querySelectorAll(selector).forEach((b) => {
          const active = b === button;
          b.classList.toggle("is-active", active);
          b.setAttribute("aria-pressed", String(active));
        });
        apply(button.dataset[attr]);
      });
    });
  };
  toggleGroup(".range-button", "range", (v) => { state.range = v; renderTrend(); renderFrequency(); });
  toggleGroup(".scale-button", "scale", (v) => { state.scale = v; renderTrend(); });
  toggleGroup(".spectrum-button", "fmax", (v) => { state.fmax = Number(v); renderSpectrum(); });

  const legend = (containerId, chartName) => {
    document.querySelectorAll(`#${containerId} .legend-toggle`).forEach((button) => {
      button.addEventListener("click", () => {
        const chart = charts[chartName];
        if (!chart) return;
        const i = Number(button.dataset.series);
        const visible = !chart.isDatasetVisible(i);
        chart.setDatasetVisibility(i, visible);
        button.classList.toggle("is-visible", visible);
        button.setAttribute("aria-pressed", String(visible));
        chart.update("none");
      });
    });
  };
  legend("trend-legend", "trend");
  legend("spectrum-legend", "spectrum");
  legend("frequency-legend", "freq");

  el.exportBtn.addEventListener("click", exportCsv);
  el.logoutBtn.addEventListener("click", async () => {
    stopListeners();
    if (auth && fb) await fb.auth.signOut(auth);
    location.reload();
  });
  el.loginForm.addEventListener("submit", login);
  el.demoBtn.addEventListener("click", () => { hideLogin(); startDemo(); });
}

// ---------------------------------------------------------------- Firebase
async function loadFirebase() {
  const [app, database, authMod] = await Promise.all([
    import(`${FIREBASE_CDN}/firebase-app.js`),
    import(`${FIREBASE_CDN}/firebase-database.js`),
    CFG.firebaseConfig.apiKey ? import(`${FIREBASE_CDN}/firebase-auth.js`) : Promise.resolve(null)
  ]);
  fb = { app, db: database, auth: authMod };
  const firebaseApp = app.getApps().length ? app.getApp() : app.initializeApp(CFG.firebaseConfig);
  db = database.getDatabase(firebaseApp);
  if (authMod) {
    auth = authMod.getAuth(firebaseApp);
    authMod.onAuthStateChanged(auth, (user) => {
      el.logoutBtn.hidden = !user;
      if (user) hideLogin();
      startListeners();
    });
  } else {
    startListeners();
  }
}

function startListeners() {
  stopListeners();
  state.permissionDenied = false;
  const D = fb.db;
  const base = CFG.MAQUINA_PATH;
  const onError = (error) => {
    if (String(error && error.message).toLowerCase().includes("permission")) {
      state.permissionDenied = true;
      if (auth && !auth.currentUser) showLogin();
      else showToast("Firebase: este usuario no tiene permiso para leer los datos.");
    } else {
      showToast(`Firebase: ${error.message}`);
    }
    updateFreshness();
  };

  unsubscribers.push(D.onValue(D.ref(db, ".info/connected"), (snap) => { state.online = snap.val() === true; updateFreshness(); }));
  unsubscribers.push(D.onValue(D.ref(db, `${base}/vivo`), (snap) => {
    const m = normalize(snap.val(), "vivo");
    if (m) setLatest(m, "vivo");
  }, onError));
  unsubscribers.push(D.onValue(D.ref(db, `${base}/ultima`), (snap) => {
    const m = normalize(snap.val(), "ultima");
    if (m) setLatest(m, "ultima");
  }, onError));
  unsubscribers.push(D.onValue(D.ref(db, `${base}/espectro`), (snap) => {
    state.spectrum = snap.val();
    renderSpectrum();
  }, onError));

  // Historial: solo las últimas HISTORIAL_MAX, y después solo lo nuevo (no se descarga todo en cada cambio)
  const historyQuery = D.query(D.ref(db, `${base}/mediciones`), D.orderByKey(), D.limitToLast(CFG.HISTORIAL_MAX));
  unsubscribers.push(D.onChildAdded(historyQuery, (snap) => addHistory(snap.key, snap.val()), onError));
  unsubscribers.push(D.onChildChanged(historyQuery, (snap) => addHistory(snap.key, snap.val())));
  unsubscribers.push(D.onChildRemoved(historyQuery, (snap) => { state.history.delete(snap.key); state.historyDirty = true; queueRender(); }));
}

function stopListeners() {
  unsubscribers.forEach((off) => { try { off(); } catch (_) { /* ya cerrado */ } });
  unsubscribers = [];
}

function showLogin() {
  el.loginOverlay.hidden = false;
  setTimeout(() => el.loginEmail.focus(), 50);
}
function hideLogin() { el.loginOverlay.hidden = true; }

async function login(event) {
  event.preventDefault();
  if (!auth) return;
  el.loginError.textContent = "";
  el.loginSubmit.disabled = true;
  try {
    await fb.auth.signInWithEmailAndPassword(auth, el.loginEmail.value.trim(), el.loginPass.value);
    el.loginPass.value = "";
  } catch (error) {
    const code = String(error.code || "");
    el.loginError.textContent = code.includes("invalid") || code.includes("wrong-password") || code.includes("user-not-found")
      ? "Correo o contraseña incorrectos."
      : code.includes("too-many") ? "Demasiados intentos. Espera un momento." : `No se pudo iniciar sesión (${code || error.message}).`;
  } finally {
    el.loginSubmit.disabled = false;
  }
}

// ---------------------------------------------------------------- exportación
async function exportCsv() {
  let rows = sortedHistory();
  try {
    if (db && fb && !state.demo) {
      showToast("Descargando el historial completo…");
      const snap = await fb.db.get(fb.db.ref(db, `${CFG.MAQUINA_PATH}/mediciones`));
      const all = [];
      snap.forEach((child) => { const m = normalize(child.val(), child.key); if (m) all.push(m); });
      rows = all.sort((a, b) => (a.t || 0) - (b.t || 0));
    }
  } catch (error) {
    showToast(`No se pudo descargar todo; se exportan las ${rows.length} mediciones cargadas.`);
  }
  if (!rows.length) { showToast("No hay mediciones para exportar."); return; }
  // Formato de Excel en español: punto y coma y coma decimal
  const dec = (v, d = 3) => (Number.isFinite(v) ? v.toFixed(d).replace(".", ",") : "");
  const header = ["fecha", "t_ms", "n", "zona", "eje_axial", "v_radial_mm_s", "vX_mm_s", "vY_mm_s", "vZ_mm_s", "fX_Hz", "fY_Hz", "fZ_Hz", "fs_Hz", "desbordes", "valida"];
  const lines = [header.join(";")].concat(rows.map((m) => [
    Number.isFinite(m.t) ? new Date(m.t).toLocaleString("es-CL") : m.fecha, Number.isFinite(m.t) ? m.t : "", Number.isFinite(m.n) ? m.n : "",
    m.zona || "", m.ejeAxial, dec(m.radial), dec(m.v[0]), dec(m.v[1]), dec(m.v[2]),
    dec(m.f[0], 1), dec(m.f[1], 1), dec(m.f[2], 1), dec(m.fs, 1), Number.isFinite(m.desbordes) ? m.desbordes : "", m.valida ? "si" : "no"
  ].join(";")));
  const blob = new Blob(["﻿", lines.join("\r\n")], { type: "text/csv;charset=utf-8" });
  const url = URL.createObjectURL(blob);
  const link = document.createElement("a");
  link.href = url;
  link.download = `isv_${CFG.MAQUINA_PATH.split("/").pop()}_${new Date().toISOString().slice(0, 10)}.csv`;
  document.body.append(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
  showToast(`${NF0.format(rows.length)} mediciones exportadas.`);
}

// ---------------------------------------------------------------- demostración
// Datos SIMULADOS para mostrar la app sin el ISV conectado. Siempre se avisa con un aviso visible.
function startDemo() {
  if (state.demo) return;
  stopListeners();
  state.demo = true;
  el.demoBanner.hidden = false;
  el.sourceLabel.textContent = "Fuente: datos simulados (demostración)";
  state.history.clear();
  state.live = [];
  state.latest = null;
  const rand = (a) => (Math.random() - 0.5) * 2 * a;
  let n = 0;
  const make = (t, drift = 0) => {
    const vx = 1.02 + rand(0.03) + drift * 0.6, vy = 0.76 + rand(0.03) + drift, vz = 0.5 + rand(0.01) + drift * 0.4;
    return { t, n: ++n, fs_Hz: 3656 + rand(3), desbordes: 0, vX: vx, vY: vy, vZ: vz, fX: 647.2 + rand(0.4), fY: Math.random() < 0.85 ? 121.4 : 647.1, fZ: 647.3 + rand(0.4), v_radial: Math.max(vy, vz), valida: true, eje_axial: "X" };
  };
  const now = Date.now();
  for (let i = 60; i > 0; i--) {
    const t = now - i * 12000;
    addHistory(String(t), make(t, (60 - i) * 0.002));
  }
  const spectrum = () => {
    const bands = (peaks) => Array.from({ length: 99 }, (_, b) => {
      const fc = 15 + 10 * b;
      let v = 0.02 + 0.06 * Math.exp(-(fc - 10) / 30) + Math.random() * 0.01;
      for (const [f, a] of peaks) if (Math.abs(fc - f) < 5) v = Math.hypot(v, a);
      return Number(v.toFixed(3));
    });
    return { f0: 10, df: 10, x: bands([[24.2, 0.15], [547.5, 0.45], [647.5, 0.8]]), y: bands([[24.2, 0.2], [121.4, 0.5], [647.5, 0.4]]), z: bands([[24.2, 0.1], [647.5, 0.42]]) };
  };
  state.spectrum = spectrum();
  renderSpectrum();
  let block = 0;
  const tick = () => {
    const t = Date.now();
    const m = make(t, 0.12);
    setLatest(normalize(m, "vivo"), "vivo");
    block++;
    if (block % 4 === 0) {
      addHistory(String(t), m);
      state.spectrum = spectrum();
      renderSpectrum();
    }
  };
  tick();
  demoTimer = setInterval(tick, 2800);
  updateFreshness();
}

// ---------------------------------------------------------------- utilidades
let toastTimer = null;
function showToast(message) {
  el.toast.textContent = message;
  el.toast.classList.add("visible");
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => el.toast.classList.remove("visible"), 3600);
}

// ---------------------------------------------------------------- inicio
async function init() {
  el.title.innerHTML = `${CFG.MAQUINA_NOMBRE.replace(/</g, "&lt;")} <span class="heading-slash">/</span> Motor`;
  el.subtitle.textContent = CFG.MAQUINA_PUNTO;
  createCharts();
  bindControls();
  setInterval(updateFreshness, 1000);
  queueRender();
  renderSpectrum();

  if (new URLSearchParams(location.search).has("demo")) { startDemo(); return; }
  try {
    await loadFirebase();
  } catch (error) {
    setBadge("error", "Sin Firebase");
    showToast("No se pudo cargar Firebase. Abre la demostración desde el botón de acceso o revisa la conexión.");
    showLogin();
  }
}

init();
