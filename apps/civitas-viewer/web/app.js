/* Civitas viewer single-page application (vanilla JS + canvas, no build step). */
'use strict';

const $ = (id) => document.getElementById(id);

const ZONE_COLORS = {
  residential: '#f2c14e',
  commercial: '#4ea5f2',
  industrial: '#b07cf2',
  mixed: '#f28c4e',
  civic: '#f25c7a',
  park: '#4cc38a',
};

const COVER_COLORS = {
  water: '#275b78',
  forest: '#2f6b3a',
  park: '#4d8c4a',
  agriculture: '#8a9a4b',
  grassland: '#6e8f5a',
  grass: '#6e8f5a',
  urban: '#7d848c',
  industrial: '#7a6f66',
  wetland: '#4b7a6a',
  bare: '#8c8069',
};

const SERVICE_COLORS = {
  housing: '#f2c14e',
  education: '#4ea5f2',
  health: '#ff6b6b',
  emergency: '#ff8a4c',
  waste: '#9aa7b4',
  water: '#4cc2ff',
  energy: '#ffe066',
  communications: '#c58cff',
};

const ENTITY_COLORS = {
  resident: '#e8eef5',
  business: '#ffd166',
  institution: '#ffd166',
  vehicle: '#ff6b6b',
  transit_vehicle: '#ff8ad8',
  freight_vehicle: '#ffb86b',
  agency: '#7ee787',
  facility: '#7ee787',
};

const ENTITY_RADIUS = {
  resident: 2.2,
  business: 3.2,
  institution: 3.2,
  vehicle: 2.4,
  transit_vehicle: 3.0,
  freight_vehicle: 2.8,
  agency: 3.0,
  facility: 3.0,
};

const POPULAR_METRICS = [
  'population', 'avg_happiness', 'unemployment_rate', 'gdp_annualized', 'municipal_budget',
  'congestion_ratio', 'mode_share_transit', 'service_coverage', 'aqi', 'avg_temperature_c',
  'flooded_parcels', 'energy_demand_mw', 'emissions_today_tco2e', 'avg_pollution', 'avg_green_cover',
];
const HIDDEN_METRIC_KEYS = new Set(['sim_time', 'day', 'minute_of_day', 'state_hash']);

const state = {
  health: null,
  runs: [],
  selectedRunId: null,
  run: null,
  entities: null,
  entityCache: new Map(),
  entityToken: 0,
  timeIndex: 0,
  metricKey: 'population',
  mapHits: [],
  mapTransform: null,
  hoverHit: null,
  selectedHit: null,
  playing: false,
  playTimer: null,
  loadToken: 0,
};

// ---------------------------------------------------------------------------
// Utilities

function esc(value) {
  return String(value === null || value === undefined ? '' : value)
    .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
}

function fmtVal(v) {
  if (v === null || v === undefined) return '—';
  if (typeof v === 'number') {
    if (!Number.isFinite(v)) return String(v);
    if (Number.isInteger(v)) return String(v);
    const a = Math.abs(v);
    if (a >= 1e6) return v.toExponential(4);
    if (a >= 1000) return v.toFixed(1);
    if (a >= 1) return Number(v.toFixed(4)).toString();
    return Number(v.toPrecision(4)).toString();
  }
  if (typeof v === 'boolean') return v ? 'true' : 'false';
  if (typeof v === 'string') return v;
  return JSON.stringify(v);
}

function fmtClock(simTime, startMinute = 0) {
  if (simTime === null || simTime === undefined) return '—';
  const day = Math.floor(simTime / 1440);
  const mod = ((simTime % 1440) + 1440) % 1440;
  const mins = (((mod + startMinute) % 1440) + 1440) % 1440;
  const hh = String(Math.floor(mins / 60)).padStart(2, '0');
  const mm = String(mins % 60).padStart(2, '0');
  return `day ${day} ${hh}:${mm}`;
}

function shortHash(h) {
  if (!h) return '—';
  return String(h).slice(0, 12);
}

function toast(message, kind = 'ok', ms = 4500) {
  const t = $('toast');
  t.textContent = message;
  t.className = `toast ${kind}`;
  clearTimeout(t._timer);
  t._timer = setTimeout(() => t.classList.add('hidden'), ms);
}

async function api(path, options = {}) {
  const init = { headers: { 'Content-Type': 'application/json' }, ...options };
  const res = await fetch(path, init);
  const text = await res.text();
  let data;
  try { data = JSON.parse(text); } catch (e) { data = { error: text || `HTTP ${res.status}` }; }
  if (!res.ok) {
    const err = new Error(data.error || `HTTP ${res.status}`);
    err.data = data;
    throw err;
  }
  return data;
}

function openModal(title, html) {
  $('modal-title').textContent = title;
  $('modal-body').innerHTML = html;
  $('modal').classList.remove('hidden');
}
function closeModal() { $('modal').classList.add('hidden'); $('modal-body').innerHTML = ''; }

function diagnosticsHtml(diags) {
  if (!diags || !diags.length) return '';
  return `<div class="diag-list">${diags.map(d => {
    const place = d.path ? ` <span class="muted">${esc(d.path)}</span>` : '';
    return `<div class="diag ${esc(d.severity)}"><strong>${esc(d.severity)}</strong>${place}: ${esc(d.message)}</div>`;
  }).join('')}</div>`;
}

// ---------------------------------------------------------------------------
// Init and runs sidebar

async function init() {
  bindEvents();
  try {
    state.health = await api('/api/health');
    $('engine-version').textContent = `engine ${state.health.engine.version} · state v${state.health.engine.state_format_version}`;
    const backends = (state.health.compute_backends_available || 'cpu').split(',').map(s => s.trim()).filter(Boolean);
    $('run-backend').innerHTML = backends.map(b => `<option value="${esc(b)}">${esc(b)}</option>`).join('');
  } catch (e) {
    toast(`Cannot reach viewer API: ${e.message}`, 'error', 8000);
  }
  await Promise.all([loadTemplateLists(), refreshRuns()]);
  const deepLinkRun = new URLSearchParams(window.location.search).get('run');
  if (deepLinkRun && state.runs.some(r => r.id === deepLinkRun)) await selectRun(deepLinkRun);
  if (!$('project-input').value.trim()) {
    const preferred = ['gridtown', 'minimal', 'riverside'].find(n => ($('template-select').options.length && Array.from($('template-select').options).some(o => o.value === n)));
    if (preferred) await loadCityTemplate(preferred);
  }
  const observer = new ResizeObserver(() => { resizeMap(); drawChart(); drawMap(); });
  observer.observe(document.querySelector('.map-wrap'));
  observer.observe($('chart').parentElement);
}

async function loadTemplateLists() {
  try {
    const cities = await api('/api/templates/cities');
    $('template-select').innerHTML = '<option value="">(choose template)</option>' +
      cities.templates.map(n => `<option value="${esc(n)}">${esc(n)}</option>`).join('');
    const scenarios = await api('/api/templates/scenarios');
    $('scenario-template-select').innerHTML = '<option value="">(none)</option>' +
      scenarios.templates.map(n => `<option value="${esc(n)}">${esc(n)}</option>`).join('');
  } catch (e) {
    toast(`Failed to load templates: ${e.message}`, 'error');
  }
}

async function loadCityTemplate(name) {
  if (!name) return;
  try {
    const data = await api(`/api/templates/city/${encodeURIComponent(name)}`);
    $('project-input').value = JSON.stringify(data.project, null, 2);
    $('template-select').value = name;
  } catch (e) {
    toast(`Template error: ${e.message}`, 'error');
  }
}

async function loadScenarioTemplate(name) {
  if (!name) { $('scenario-input').value = ''; return; }
  try {
    const data = await api(`/api/templates/scenario/${encodeURIComponent(name)}`);
    $('scenario-input').value = JSON.stringify(data.scenario, null, 2);
  } catch (e) {
    toast(`Scenario template error: ${e.message}`, 'error');
  }
}

async function refreshRuns() {
  try {
    const data = await api('/api/runs');
    state.runs = data.runs || [];
    renderRunList();
  } catch (e) {
    $('run-list').innerHTML = `<div class="muted">Failed to load runs: ${esc(e.message)}</div>`;
  }
}

function renderRunList() {
  const box = $('run-list');
  if (!state.runs.length) {
    box.innerHTML = '<div class="muted">No runs in the workspace yet. Start one from a template on the right.</div>';
    return;
  }
  box.innerHTML = state.runs.map(r => {
    const pills = [];
    if (r.status === 'completed') pills.push('<span class="pill ok">completed</span>');
    else pills.push(`<span class="pill">${esc(r.status)}</span>`);
    if (r.is_branch) pills.push(`<span class="pill branch">branch @${r.branch_from_time}</span>`);
    if (r.resumed) pills.push('<span class="pill resumed">resumed</span>');
    const sim = r.has_result ? `${r.final_sim_time}` : `${r.end_minute}`;
    const selected = r.id === state.selectedRunId ? ' selected' : '';
    return `<div class="run-item${selected}" data-run-id="${esc(r.id)}">
      <div class="ri-top"><span class="ri-name">${esc(r.name || r.id)}</span><span class="muted mono">${esc(r.id)}</span></div>
      <div class="ri-sub">
        ${r.scenario ? `<span>${esc(r.scenario)}</span>` : '<span>no scenario</span>'}
        <span>t=${esc(sim)}/${esc(r.end_minute)}</span>
        <span>${esc(r.backend || '?')}</span>
        <span>seed ${esc(r.seed)}</span>
      </div>
      <div class="ri-top">${pills.join('')}</div>
    </div>`;
  }).join('');
  box.querySelectorAll('.run-item').forEach(node => {
    node.addEventListener('click', () => selectRun(node.dataset.runId));
  });
}

async function selectRun(id) {
  state.selectedRunId = id;
  stopPlay();
  try { window.history.replaceState(null, '', `?run=${encodeURIComponent(id)}`); } catch (e) { /* ignore */ }
  renderRunList();
  const token = ++state.loadToken;
  try {
    const doc = await api(`/api/run/${encodeURIComponent(id)}`);
    if (token !== state.loadToken) return;
    setRun(doc);
  } catch (e) {
    toast(`Cannot load run: ${e.message}`, 'error');
  }
}

function setRun(doc) {
  state.run = doc;
  state.entities = null;
  state.entityCache = new Map();
  state.selectedHit = null;
  state.hoverHit = null;
  const metrics = doc.metrics || [];
  state.timeIndex = metrics.length ? metrics.length - 1 : 0;
  const keys = collectMetricKeys(metrics);
  if (!keys.includes(state.metricKey)) {
    state.metricKey = POPULAR_METRICS.find(k => keys.includes(k)) || keys[0] || 'population';
  }
  $('empty-state').classList.add('hidden');
  $('run-view').classList.remove('hidden');
  renderHeader();
  renderBadges();
  renderLegend();
  renderMetricSelect(keys);
  const slider = $('time-slider');
  slider.min = 0;
  slider.max = Math.max(0, metrics.length - 1);
  slider.value = state.timeIndex;
  slider.disabled = metrics.length <= 1;
  $('tick-start').textContent = metrics.length ? metrics[0].sim_time : '0';
  $('tick-end').textContent = metrics.length ? metrics[metrics.length - 1].sim_time : '0';
  clearInspector();
  updateTimeline();
  resizeMap();
  drawMap();
}

function metricValue(sample, key) {
  if (!sample) return undefined;
  if (key.startsWith('plugin_metrics.')) {
    const pm = sample.plugin_metrics;
    return pm && typeof pm === 'object' ? pm[key.slice('plugin_metrics.'.length)] : undefined;
  }
  return sample[key];
}

function collectMetricKeys(metrics) {
  const keys = new Set();
  for (const sample of metrics) {
    for (const [k, v] of Object.entries(sample)) {
      if (!HIDDEN_METRIC_KEYS.has(k) && typeof v === 'number') keys.add(k);
      if (k === 'plugin_metrics' && v && typeof v === 'object') {
        for (const [pk, pv] of Object.entries(v)) {
          if (typeof pv === 'number') keys.add(`plugin_metrics.${pk}`);
        }
      }
    }
  }
  const popular = POPULAR_METRICS.filter(k => keys.has(k));
  const rest = Array.from(keys).filter(k => !popular.includes(k)).sort();
  return popular.concat(rest);
}

function renderMetricSelect(keys) {
  $('metric-select').innerHTML = keys.map(k => `<option value="${esc(k)}">${esc(k)}</option>`).join('');
  $('metric-select').value = state.metricKey;
}

function renderHeader() {
  const doc = state.run;
  const s = doc.summary || {};
  const m = doc.manifest || {};
  $('run-title').textContent = s.name || s.id;
  const parts = [];
  parts.push(`<span class="mono">${esc(s.id)}</span>`);
  if (s.scenario) parts.push(`scenario <strong>${esc(s.scenario)}</strong>`);
  if (m.engine) parts.push(`engine ${esc(m.engine.version)}`);
  $('run-subtitle').innerHTML = parts.join(' · ');
}

function renderBadges() {
  const doc = state.run;
  const s = doc.summary || {};
  const m = doc.manifest || {};
  const compute = m.compute || {};
  const cfg = m.config || {};
  const result = m.result || {};
  const badges = [];
  const badge = (k, v) => badges.push(`<span class="badge"><strong>${esc(k)}</strong>${esc(v)}</span>`);
  badge('status', s.status || '?');
  badge('sim', `${s.final_sim_time || (s.has_result ? result.final_sim_time : 0)} / ${s.end_minute} min`);
  badge('seed', s.seed);
  badge('backend', `${s.backend || '?'}${compute.fallback_used ? ' (fallback: ' + compute.fallback_reason + ')' : ''}`);
  if (compute.device_name) badge('device', compute.device_name);
  if (compute.distributed) badge('distributed', `${compute.distributed.worker_count} workers, ${compute.distributed.env_tasks} env tasks`);
  badge('metrics', `${(doc.metrics || []).length} samples`);
  badge('events', `${(doc.history || []).length}`);
  badge('checkpoints', `${(doc.checkpoints || []).length}`);
  if (s.final_state_hash) badge('state', shortHash(s.final_state_hash));
  if (m.variant && m.variant.name) badge('variant', m.variant.name);
  if (m.plugins && m.plugins.length) badge('plugins', m.plugins.map(p => p.name + '@' + p.version).join(', '));
  if (cfg.metric_every_minutes) badge('cadence', `metrics ${cfg.metric_every_minutes}m / snapshots ${cfg.snapshot_every_minutes}m`);
  $('run-badges').innerHTML = badges.join('');
}

function renderLegend() {
  const scene = state.run.scene;
  const items = [];
  if (scene) {
    for (const zone of Object.keys(ZONE_COLORS)) {
      if (scene.parcels.some(p => p.zone === zone)) {
        items.push(`<span class="legend-item"><span class="legend-swatch" style="background:${ZONE_COLORS[zone]}"></span>${zone}</span>`);
      }
    }
    if (scene.transit_lines.length) items.push('<span class="legend-item"><span class="legend-swatch" style="background:#ff9a3c"></span>transit</span>');
    items.push('<span class="legend-item"><span class="legend-swatch" style="background:#5b6673"></span>road</span>');
    items.push('<span class="legend-item"><span class="legend-swatch" style="background:#e8eef5;border-radius:50%"></span>agent</span>');
    items.push('<span class="legend-item"><span class="legend-swatch" style="background:#ff6b6b;border-radius:50%"></span>vehicle</span>');
    items.push('<span class="legend-item"><span class="legend-swatch" style="background:#ffd166"></span>business</span>');
    items.push('<span class="legend-item"><span class="legend-swatch" style="background:#7ee787;transform:rotate(45deg)"></span>service</span>');
  }
  $('map-legend').innerHTML = items.join('');
}

// ---------------------------------------------------------------------------
// Timeline

function currentSample() {
  const metrics = state.run && state.run.metrics;
  if (!metrics || !metrics.length) return null;
  return metrics[Math.max(0, Math.min(state.timeIndex, metrics.length - 1))];
}
function currentTime() {
  const s = currentSample();
  return s ? s.sim_time : 0;
}

function updateTimeline() {
  const doc = state.run;
  if (!doc) return;
  const metrics = doc.metrics || [];
  const sample = currentSample();
  const startMinute = doc.scene && doc.scene.world ? doc.scene.world.start_minute_of_day : 0;
  const t = sample ? sample.sim_time : 0;
  $('time-slider').value = state.timeIndex;
  $('timeline-label').textContent = `t=${t} · ${fmtClock(t, startMinute)} · sample ${metrics.length ? state.timeIndex + 1 : 0}/${metrics.length}`;
  $('metrics-time').textContent = `t=${t}`;
  $('map-time').textContent = `t=${t} (${fmtClock(t, startMinute)})`;
  renderMetrics(sample);
  renderHistory();
  renderLogs();
  drawChart();
  fetchEntities();
  if (state.selectedHit && state.selectedHit.kind === 'entity') {
    inspectEntity(state.selectedHit.id, false);
  }
  updateEntityCount();
}

function renderMetrics(sample) {
  const box = $('metrics-table');
  if (!sample) { box.innerHTML = '<div class="muted">No metric samples recorded.</div>'; return; }
  const rows = [];
  for (const [k, v] of Object.entries(sample)) {
    if (HIDDEN_METRIC_KEYS.has(k)) continue;
    if (typeof v !== 'number' && typeof v !== 'string' && typeof v !== 'boolean') continue;
    rows.push(`<div class="metric-row"><span class="mk">${esc(k)}</span><span class="mv">${esc(fmtVal(v))}</span></div>`);
  }
  for (const [k, v] of Object.entries(sample)) {
    if (k === 'plugin_metrics' && v && typeof v === 'object') {
      for (const [pk, pv] of Object.entries(v)) {
        rows.push(`<div class="metric-row"><span class="mk">plugin: ${esc(pk)}</span><span class="mv">${esc(fmtVal(pv))}</span></div>`);
      }
      continue;
    }
    if (v && typeof v === 'object') {
      rows.push(`<div class="metric-row"><span class="mk">${esc(k)}</span><span class="mv">${esc(JSON.stringify(v))}</span></div>`);
    }
  }
  box.innerHTML = rows.join('');
}

function renderHistory() {
  const doc = state.run;
  const filter = ($('history-filter').value || '').trim().toLowerCase();
  const t = currentTime();
  const all = doc.history || [];
  const shown = [];
  let matchingTotal = 0;
  for (const rec of all) {
    if ((rec.time || 0) > t) continue;
    if (filter) {
      const hay = `${rec.type || ''} ${rec.source || ''} ${JSON.stringify(rec.data || {})}`.toLowerCase();
      if (!hay.includes(filter)) continue;
    }
    matchingTotal++;
    shown.push(rec);
  }
  $('history-count').textContent = `${shown.length} of ${all.length} up to t=${t}`;
  const slice = shown.slice(-250).reverse();
  if (!slice.length) {
    $('history-list').innerHTML = '<div class="muted">No domain events up to the selected time.</div>';
    return;
  }
  $('history-list').innerHTML = slice.map(rec => {
    const data = rec.data && Object.keys(rec.data).length ? JSON.stringify(rec.data) : '';
    return `<div class="history-item">
      <span class="hi-time">t=${esc(rec.time)}</span>
      <span class="hi-type">${esc(rec.type)}</span>
      <span class="hi-src">${esc(rec.source || '')}</span>
      <span class="hi-data">${esc(data)}</span>
    </div>`;
  }).join('');
}

function renderLogs() {
  const doc = state.run;
  const t = currentTime();
  const level = $('logs-level').value;
  const all = doc.logs || [];
  const shown = [];
  for (const rec of all) {
    if ((rec.time || 0) > t) continue;
    if (level && rec.level !== level) continue;
    shown.push(rec);
  }
  $('logs-count').textContent = `${shown.length} of ${all.length} up to t=${t}`;
  const slice = shown.slice(-250).reverse();
  if (!slice.length) {
    $('logs-list').innerHTML = '<div class="muted">No log records up to the selected time.</div>';
    return;
  }
  $('logs-list').innerHTML = slice.map(rec => {
    const fields = rec.fields && Object.keys(rec.fields).length ? JSON.stringify(rec.fields) : '';
    return `<div class="log-item">
      <span class="hi-time">t=${esc(rec.time)}</span>
      <span class="log-level ${esc(rec.level || 'info')}">${esc(rec.level || 'info')}</span>
      <span class="hi-src">${esc(rec.subsystem || '')}</span>
      <span>${esc(rec.message || '')}</span>
      <span class="hi-data">${esc(fields)}</span>
    </div>`;
  }).join('');
}

function chartCanvas() {
  const c = $('chart');
  const dpr = window.devicePixelRatio || 1;
  const cw = Math.max(50, c.clientWidth), ch = Math.max(40, c.clientHeight);
  if (c.width !== Math.round(cw * dpr) || c.height !== Math.round(ch * dpr)) {
    c.width = Math.round(cw * dpr);
    c.height = Math.round(ch * dpr);
  }
  const ctx = c.getContext('2d');
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  return { ctx, cw, ch };
}

function drawChart() {
  const c = $('chart');
  if (!c.offsetParent) return;
  const { ctx, cw, ch } = chartCanvas();
  ctx.clearRect(0, 0, cw, ch);
  ctx.fillStyle = '#0b1016';
  ctx.fillRect(0, 0, cw, ch);
  const doc = state.run;
  if (!doc) return;
  const samples = doc.metrics || [];
  const key = state.metricKey;
  const pts = [];
  samples.forEach((s, i) => {
    const v = metricValue(s, key);
    if (typeof v === 'number' && Number.isFinite(v)) pts.push({ i, t: s.sim_time, v });
  });
  if (!pts.length) {
    ctx.fillStyle = '#8a9aac';
    ctx.font = '12px sans-serif';
    ctx.fillText(`No numeric samples for '${key}'`, 12, ch / 2);
    return;
  }
  const left = 58, right = 10, top = 10, bottom = 20;
  const plotW = Math.max(10, cw - left - right), plotH = Math.max(10, ch - top - bottom);
  let tmin = pts[0].t, tmax = pts[pts.length - 1].t;
  if (tmin === tmax) { tmin -= 1; tmax += 1; }
  let vmin = Math.min(...pts.map(p => p.v)), vmax = Math.max(...pts.map(p => p.v));
  if (vmin === vmax) { const pad = Math.abs(vmin) > 1 ? Math.abs(vmin) * 0.05 : 1; vmin -= pad; vmax += pad; }
  const xOf = (t) => left + ((t - tmin) / (tmax - tmin)) * plotW;
  const yOf = (v) => top + (1 - (v - vmin) / (vmax - vmin)) * plotH;

  ctx.strokeStyle = '#1d2a36';
  ctx.lineWidth = 1;
  ctx.fillStyle = '#8a9aac';
  ctx.font = '10px ui-monospace, monospace';
  ctx.textAlign = 'right';
  ctx.textBaseline = 'middle';
  for (let g = 0; g <= 3; g++) {
    const frac = g / 3;
    const y = top + frac * plotH;
    ctx.beginPath(); ctx.moveTo(left, y); ctx.lineTo(left + plotW, y); ctx.stroke();
    const v = vmax - frac * (vmax - vmin);
    ctx.fillText(fmtVal(v).slice(0, 10), left - 6, y);
  }
  ctx.textAlign = 'left';
  ctx.textBaseline = 'alphabetic';
  ctx.fillText(`t=${tmin}`, left, ch - 5);
  ctx.textAlign = 'right';
  ctx.fillText(`t=${tmax}`, left + plotW, ch - 5);
  ctx.textAlign = 'center';
  ctx.fillStyle = '#9fd4ff';
  ctx.fillText(key, left + plotW / 2, ch - 5);

  // Line
  ctx.strokeStyle = '#4cc2ff';
  ctx.lineWidth = 1.6;
  ctx.beginPath();
  pts.forEach((p, idx) => {
    const x = xOf(p.t), y = yOf(p.v);
    if (idx === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
  });
  ctx.stroke();

  // Current sample marker and guide line
  const cur = currentSample();
  const curVal = metricValue(cur, key);
  if (cur && typeof curVal === 'number') {
    const x = xOf(cur.sim_time), y = yOf(curVal);
    ctx.strokeStyle = 'rgba(126, 231, 135, 0.35)';
    ctx.beginPath(); ctx.moveTo(x, top); ctx.lineTo(x, top + plotH); ctx.stroke();
    ctx.fillStyle = '#7ee787';
    ctx.beginPath(); ctx.arc(x, y, 3.5, 0, Math.PI * 2); ctx.fill();
  } else {
    const t = currentTime();
    const x = xOf(t);
    ctx.strokeStyle = 'rgba(126, 231, 135, 0.35)';
    ctx.beginPath(); ctx.moveTo(x, top); ctx.lineTo(x, top + plotH); ctx.stroke();
  }
}

// ---------------------------------------------------------------------------
// Map

const mapCanvas = $('map');

function resizeMap() {
  if (!mapCanvas || !mapCanvas.offsetParent) return;
  const dpr = window.devicePixelRatio || 1;
  const cw = Math.max(50, mapCanvas.clientWidth), ch = Math.max(50, mapCanvas.clientHeight);
  if (mapCanvas.width !== Math.round(cw * dpr) || mapCanvas.height !== Math.round(ch * dpr)) {
    mapCanvas.width = Math.round(cw * dpr);
    mapCanvas.height = Math.round(ch * dpr);
  }
  state.mapTransform = null;
}

function getMapCtx() {
  const dpr = window.devicePixelRatio || 1;
  const cw = mapCanvas.clientWidth, ch = mapCanvas.clientHeight;
  if (mapCanvas.width !== Math.round(cw * dpr) || mapCanvas.height !== Math.round(ch * dpr)) {
    mapCanvas.width = Math.round(cw * dpr);
    mapCanvas.height = Math.round(ch * dpr);
  }
  const ctx = mapCanvas.getContext('2d');
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  return { ctx, cw, ch };
}

function computeTransform(scene, cw, ch) {
  const W = scene.world.width_m || 1000;
  const H = scene.world.height_m || 1000;
  const pad = 10;
  const s = Math.min((cw - 2 * pad) / W, (ch - 2 * pad) / H);
  const ox = (cw - W * s) / 2;
  const oy = (ch - H * s) / 2;
  return { s, ox, oy, W, H, cw, ch };
}

function drawMap() {
  const scene = state.run && state.run.scene;
  if (!mapCanvas || !mapCanvas.offsetParent) return;
  const { ctx, cw, ch } = getMapCtx();
  ctx.clearRect(0, 0, cw, ch);
  ctx.fillStyle = '#0b1016';
  ctx.fillRect(0, 0, cw, ch);
  state.mapHits = [];
  if (!scene) {
    ctx.fillStyle = '#8a9aac';
    ctx.font = '13px sans-serif';
    ctx.fillText('No scene data available for this run.', 16, 30);
    return;
  }
  const tr = computeTransform(scene, cw, ch);
  state.mapTransform = tr;
  const S = (x) => tr.ox + x * tr.s;
  const SY = (y) => tr.oy + y * tr.s;

  // Terrain grid
  const terrain = scene.terrain;
  if (terrain && terrain.cols > 0 && terrain.rows > 0) {
    const cs = terrain.cell_size_m;
    const cellPx = cs * tr.s;
    for (let r = 0; r < terrain.rows; r++) {
      for (let c = 0; c < terrain.cols; c++) {
        const i = r * terrain.cols + c;
        const cover = (terrain.land_cover && terrain.land_cover[i]) || 'grass';
        let color = COVER_COLORS[cover] || COVER_COLORS.grass;
        if (terrain.water && terrain.water[i]) color = COVER_COLORS.water;
        ctx.fillStyle = color;
        ctx.fillRect(S(c * cs), SY(r * cs), cellPx + 0.5, cellPx + 0.5);
        // Subtle elevation darkening at the top-left corner.
        const elev = terrain.elevation_m && typeof terrain.elevation_m[i] === 'number' ? terrain.elevation_m[i] : 0;
        const shade = Math.max(0, Math.min(0.35, elev / 80));
        if (shade > 0.01) {
          ctx.fillStyle = `rgba(0,0,0,${(shade * 0.6).toFixed(3)})`;
          ctx.fillRect(S(c * cs), SY(r * cs), cellPx + 0.5, cellPx + 0.5);
        }
      }
    }
  }

  // Parcels
  const showLabels = $('toggle-labels').checked;
  for (const p of scene.parcels) {
    const x = S(p.x), y = SY(p.y), w = p.width_m * tr.s, h = p.height_m * tr.s;
    const base = ZONE_COLORS[p.zone] || '#9aa7b4';
    ctx.globalAlpha = p.developed === false ? 0.16 : 0.42;
    ctx.fillStyle = base;
    ctx.fillRect(x, y, w, h);
    ctx.globalAlpha = 0.95;
    ctx.strokeStyle = base;
    ctx.lineWidth = 1;
    ctx.strokeRect(x + 0.5, y + 0.5, Math.max(0, w - 1), Math.max(0, h - 1));
    if (showLabels && w > 46 && h > 16) {
      ctx.fillStyle = '#f4f8fc';
      ctx.font = '10px sans-serif';
      ctx.textAlign = 'center';
      ctx.textBaseline = 'middle';
      const label = p.name || p.key;
      ctx.fillText(label.length > 18 ? label.slice(0, 17) + '…' : label, x + w / 2, y + h / 2, w - 4);
    }
  }
  ctx.globalAlpha = 1;

  // Edge dynamics (congestion colouring) from the entity snapshot, if any.
  const flowById = new Map();
  if (state.entities && state.entities.edge_dynamics) {
    for (const ed of state.entities.edge_dynamics) flowById.set(ed.id, ed);
  }
  const nodeById = new Map();
  for (const n of scene.nodes) nodeById.set(n.id, n);

  // Network edges
  for (const e of scene.edges) {
    const a = nodeById.get(e.from), b = nodeById.get(e.to);
    if (!a || !b) continue;
    const dyn = flowById.get(e.id);
    ctx.beginPath();
    ctx.moveTo(S(a.x), SY(a.y));
    ctx.lineTo(S(b.x), SY(b.y));
    if (e.kind === 'rail') {
      ctx.strokeStyle = '#b7a58a';
      ctx.lineWidth = 2.2;
      ctx.setLineDash([]);
    } else if (e.kind === 'pedestrian') {
      ctx.strokeStyle = '#6f97a8';
      ctx.lineWidth = 1.1;
      ctx.setLineDash([3, 3]);
    } else {
      let roadColor = '#59646f';
      if (dyn && dyn.closed) roadColor = '#ff5c5c';
      else if (dyn && dyn.flow_vph > 0 && e.capacity_vph) {
        const ratio = Math.min(1.5, dyn.flow_vph / (e.capacity_vph || 1));
        if (ratio > 0.35) {
          const k = Math.min(1, (ratio - 0.35) / 1.0);
          const rr = Math.round(110 + 145 * k), gg = Math.round(120 - 50 * k), bb = Math.round(130 - 80 * k);
          roadColor = `rgb(${rr},${gg},${bb})`;
        }
      }
      ctx.strokeStyle = roadColor;
      ctx.lineWidth = Math.max(1, Math.min(3.2, (e.lanes || 1) * 0.7));
      ctx.setLineDash([]);
    }
    ctx.stroke();
  }
  ctx.setLineDash([]);

  // Transit lines
  for (const line of scene.transit_lines) {
    if (!line.stops || line.stops.length < 2) continue;
    ctx.beginPath();
    line.stops.forEach((stop, i) => {
      if (i === 0) ctx.moveTo(S(stop.x), SY(stop.y));
      else ctx.lineTo(S(stop.x), SY(stop.y));
    });
    ctx.strokeStyle = line.mode === 'rail' ? '#ff6f61' : '#ff9a3c';
    ctx.lineWidth = 1.8;
    ctx.globalAlpha = 0.85;
    ctx.stroke();
    ctx.globalAlpha = 1;
    for (const stop of line.stops) {
      ctx.beginPath();
      ctx.arc(S(stop.x), SY(stop.y), 2.6, 0, Math.PI * 2);
      ctx.fillStyle = '#0f1419';
      ctx.fill();
      ctx.strokeStyle = line.mode === 'rail' ? '#ff6f61' : '#ff9a3c';
      ctx.lineWidth = 1.4;
      ctx.stroke();
    }
  }

  // Network nodes (small markers; clickable)
  for (const n of scene.nodes) {
    const x = S(n.x), y = SY(n.y);
    ctx.fillStyle = n.signalized ? '#ffd166' : '#8a9aac';
    ctx.fillRect(x - 1.5, y - 1.5, 3, 3);
    state.mapHits.push({ kind: 'node', id: n.id, x, y, r: 5, label: `node ${n.key || n.id}` });
  }

  // Services
  if ($('toggle-services').checked) {
    for (const s of scene.services) {
      const x = S(s.x), y = SY(s.y);
      const color = SERVICE_COLORS[s.type] || '#7ee787';
      ctx.save();
      ctx.translate(x, y);
      ctx.rotate(Math.PI / 4);
      ctx.fillStyle = color;
      ctx.fillRect(-3.5, -3.5, 7, 7);
      ctx.strokeStyle = '#0b1016';
      ctx.lineWidth = 1;
      ctx.strokeRect(-3.5, -3.5, 7, 7);
      ctx.restore();
      state.mapHits.push({ kind: 'service', id: s.id, x, y, r: 7, label: `service ${s.name} (${s.type})` });
    }
  }

  // Parcel hit regions
  for (const p of scene.parcels) {
    state.mapHits.push({
      kind: 'parcel', id: p.id, parcel: p,
      x: S(p.x + p.width_m / 2), y: SY(p.y + p.height_m / 2),
      r: 0, label: `parcel ${p.name || p.key} (${p.zone})`,
      rect: { x: S(p.x), y: SY(p.y), w: p.width_m * tr.s, h: p.height_m * tr.s },
    });
  }

  // Agents
  if ($('toggle-entities').checked && state.entities && state.entities.entities) {
    const ents = state.entities.entities;
    let drawn = 0;
    const maxDraw = 12000;
    for (const e of ents) {
      if (!e.active) continue;
      if (e.kind === 'household') continue;
      if (drawn >= maxDraw) break;
      const x = S(e.x), y = SY(e.y);
      if (x < -10 || y < -10 || x > cw + 10 || y > ch + 10) continue;
      const r = ENTITY_RADIUS[e.kind] || 2.2;
      ctx.beginPath();
      ctx.arc(x, y, r, 0, Math.PI * 2);
      ctx.fillStyle = ENTITY_COLORS[e.kind] || '#e8eef5';
      ctx.globalAlpha = 0.88;
      ctx.fill();
      ctx.globalAlpha = 1;
      state.mapHits.push({ kind: 'entity', id: e.id, entity: e, x, y, r: Math.max(4.5, r + 2.5), label: `${e.kind} ${e.id}${e.name ? ' · ' + e.name : ''}` });
      drawn++;
    }
  }

  // Highlight selected / hovered hit
  const highlight = state.hoverHit || state.selectedHit;
  if (highlight) {
    ctx.strokeStyle = state.selectedHit === highlight ? '#7ee787' : '#ffffff';
    ctx.lineWidth = 1.5;
    if (highlight.rect) {
      ctx.strokeRect(highlight.rect.x + 1, highlight.rect.y + 1, Math.max(0, highlight.rect.w - 2), Math.max(0, highlight.rect.h - 2));
    } else {
      ctx.beginPath();
      ctx.arc(highlight.x, highlight.y, (highlight.r || 4) + 3, 0, Math.PI * 2);
      ctx.stroke();
    }
  }
}

function updateEntityCount() {
  const n = state.entities && state.entities.entities ? state.entities.entities.length : 0;
  const cp = state.entities ? state.entities.checkpoint : '';
  $('map-entity-count').textContent = state.entities ? `${n} entities @ ${cp.replace('.json.gz', '')}` : '';
}

function hitAt(cssX, cssY) {
  let best = null;
  let bestScore = Infinity;
  for (let i = state.mapHits.length - 1; i >= 0; i--) {
    const h = state.mapHits[i];
    if (h.kind === 'parcel') {
      if (cssX >= h.rect.x && cssY >= h.rect.y && cssX <= h.rect.x + h.rect.w && cssY <= h.rect.y + h.rect.h) {
        const score = h.rect.w * h.rect.h + 1e9; // prefer anything smaller on top
        if (score < bestScore) { best = h; bestScore = score; }
      }
    } else {
      const d = Math.hypot(cssX - h.x, cssY - h.y);
      if (d <= h.r) {
        // Smallest radius wins so agents remain clickable on top of parcels.
        const score = h.r + d * 0.01;
        if (score < bestScore) { best = h; bestScore = score; }
      }
    }
  }
  return best;
}

function mapPointer(evt) {
  const rect = mapCanvas.getBoundingClientRect();
  return { x: evt.clientX - rect.left, y: evt.clientY - rect.top };
}

function onMapMove(evt) {
  if (!state.run) return;
  const { x, y } = mapPointer(evt);
  const hit = hitAt(x, y);
  const tip = $('map-tooltip');
  if (hit !== state.hoverHit) {
    state.hoverHit = hit;
    drawMap();
  }
  if (hit) {
    tip.textContent = hit.label;
    tip.classList.remove('hidden');
    const wrapRect = mapCanvas.parentElement.getBoundingClientRect();
    let tx = x + 12, ty = y + 12;
    const tw = tip.offsetWidth || 160;
    if (tx + tw > wrapRect.width - 6) tx = Math.max(4, x - tw - 10);
    if (ty + 26 > wrapRect.height - 6) ty = Math.max(4, y - 28);
    tip.style.left = `${tx}px`;
    tip.style.top = `${ty}px`;
    mapCanvas.style.cursor = 'pointer';
  } else {
    tip.classList.add('hidden');
    mapCanvas.style.cursor = 'crosshair';
  }
}

function onMapLeave() {
  if (state.hoverHit) { state.hoverHit = null; drawMap(); }
  $('map-tooltip').classList.add('hidden');
}

async function onMapClick(evt) {
  if (!state.run) return;
  const { x, y } = mapPointer(evt);
  const hit = hitAt(x, y);
  state.selectedHit = hit;
  drawMap();
  if (!hit) { clearInspector(); return; }
  if (hit.kind === 'entity') {
    await inspectEntity(hit.id, true);
  } else if (hit.kind === 'parcel') {
    await inspectParcel(hit.parcel);
  } else if (hit.kind === 'node') {
    showNode(hit.id);
  } else if (hit.kind === 'service') {
    showService(hit.id);
  }
}

// ---------------------------------------------------------------------------
// Inspector

function clearInspector() {
  state.selectedHit = null;
  $('inspector-body').innerHTML = '<div class="muted">Click an agent, parcel, node or service on the map.</div>';
  if (state.run) drawMap();
}

function scalarGrid(obj) {
  const rows = [];
  for (const [k, v] of Object.entries(obj || {})) {
    if (v !== null && typeof v === 'object') continue;
    rows.push(`<div class="k">${esc(k)}</div><div class="v">${esc(fmtVal(v))}</div>`);
  }
  return rows.length ? `<div class="kv">${rows.join('')}</div>` : '';
}

function renderInspectObject(title, obj) {
  const root = obj && obj.found !== undefined ? obj : (obj || {});
  const sections = [];
  for (const [k, v] of Object.entries(root)) {
    if (v && typeof v === 'object' && !Array.isArray(v)) {
      sections.push(`<div class="inspector-section">${esc(k)}</div>${scalarGrid(v)}`);
      // Show nested scalar-only sub-objects too (e.g. resident.needs).
      for (const [kk, vv] of Object.entries(v)) {
        if (vv && typeof vv === 'object' && !Array.isArray(vv)) {
          sections.push(`<div class="inspector-section">${esc(k)}.${esc(kk)}</div>${scalarGrid(vv)}`);
        }
      }
    }
  }
  const photos = [];
  const top = scalarGrid(root);
  return `<div class="inspector-title"><strong>${esc(title)}</strong></div>${top}${sections.join('')}
    <div class="inspector-section">raw</div><pre>${esc(JSON.stringify(obj, null, 2))}</pre>`;
}

function showInspector(title, html) {
  $('inspector-body').innerHTML = `<div class="inspector-title"><strong>${esc(title)}</strong></div>${html}`;
}

function showNode(id) {
  const scene = state.run.scene;
  const n = scene.nodes.find(nn => nn.id === id);
  if (!n) return;
  const edges = scene.edges.filter(e => e.from === id || e.to === id);
  const dyn = (state.entities && state.entities.edge_dynamics || []).filter(ed => edges.some(e => e.id === ed.id));
  showInspector(`Network node ${n.key || n.id}`, `${scalarGrid({ id: n.id, key: n.key, x: n.x, y: n.y, signalized: n.signalized, edges: edges.length })}
    <div class="inspector-section">Incident edges</div>
    <pre>${esc(JSON.stringify(edges.map(e => ({ id: e.id, key: e.key, kind: e.kind, from: e.from, to: e.to, length_m: Math.round(e.length_m), speed_kph: e.speed_kph, lanes: e.lanes })), null, 2))}</pre>
    <div class="inspector-section">Checkpoint flow state</div><pre>${esc(JSON.stringify(dyn, null, 2))}</pre>`);
}

function showService(id) {
  const scene = state.run.scene;
  const s = scene.services.find(ss => ss.id === id);
  if (!s) return;
  showInspector(`Service ${s.name}`, scalarGrid(s));
}

async function inspectEntity(id, scroll) {
  const run = state.run;
  if (!run) return;
  const t = currentTime();
  $('inspector-body').innerHTML = '<div class="muted">Inspecting entity…</div>';
  try {
    const data = await api(`/api/run/${encodeURIComponent(run.id)}/inspect/entity?id=${encodeURIComponent(id)}&at=${encodeURIComponent(t)}`);
    if (state.run !== run) return;
    const e = data.entity || {};
    const title = `${e.kind || 'Entity'} ${id}${e.name ? ' · ' + e.name : ''}`;
    const body = `<div class="muted mono">checkpoint ${esc(data.checkpoint)} · sim_time ${esc(data.sim_time)}</div>` +
      renderInspectObject(title, e);
    $('inspector-body').innerHTML = body;
  } catch (err) {
    $('inspector-body').innerHTML = `<div class="message error">${esc(err.message)}</div>`;
  }
}

async function inspectParcel(p) {
  const run = state.run;
  if (!run) return;
  const t = currentTime();
  const cx = p.x + p.width_m / 2, cy = p.y + p.height_m / 2;
  $('inspector-body').innerHTML = '<div class="muted">Inspecting parcel…</div>';
  const local = scalarGrid({
    id: p.id, key: p.key, name: p.name, neighborhood: p.neighborhood, zone: p.zone,
    building_type: p.building_type, floors: p.floors, units: p.units, jobs: p.jobs,
    density: p.density, green_ratio: p.green_ratio, developed: p.developed,
    x: p.x, y: p.y, width_m: p.width_m, height_m: p.height_m,
  });
  let extra = '';
  try {
    const data = await api(`/api/run/${encodeURIComponent(run.id)}/inspect/location?x=${cx}&y=${cy}&at=${encodeURIComponent(t)}`);
    if (state.run !== run) return;
    const loc = data.location || {};
    extra = `<div class="muted mono">checkpoint ${esc(data.checkpoint)} · sim_time ${esc(data.sim_time)}</div>` +
      `<div class="inspector-section">Engine location state</div>` +
      renderInspectObject(`Parcel ${p.name || p.key}`, { ...p, location: loc });
  } catch (err) {
    extra = `<div class="message error">${esc(err.message)}</div>`;
  }
  $('inspector-body').innerHTML = `<div class="inspector-title"><strong>${esc(p.name || p.key)}</strong></div>${local}${extra}`;
}

// ---------------------------------------------------------------------------
// Entity snapshots

async function fetchEntities() {
  const run = state.run;
  if (!run) return;
  const t = currentTime();
  const key = `${run.id}|${t}`;
  if (state.entityCache.has(key)) {
    state.entities = state.entityCache.get(key);
    updateEntityCount();
    drawMap();
    return;
  }
  const token = ++state.entityToken;
  try {
    const data = await api(`/api/run/${encodeURIComponent(run.id)}/entities?at=${encodeURIComponent(t)}`);
    state.entityCache.set(key, data);
    if (token !== state.entityToken || state.run !== run) return;
    state.entities = data;
    updateEntityCount();
    drawMap();
  } catch (err) {
    if (token === state.entityToken) {
      state.entities = null;
      updateEntityCount();
      drawMap();
    }
  }
}

// ---------------------------------------------------------------------------
// Run controls: resume / branch / replay / compare

function openResumeDialog() {
  const s = state.run.summary;
  openModal('Resume run from latest checkpoint', `
    <p>Restores the latest checkpoint of <span class="mono">${esc(s.id)}</span> and continues the deterministic kernel. The output streams are rewritten from the checkpoint, so resumed runs stay replayable and produce the same hashes as an uninterrupted run.</p>
    <div class="row">
      <label>Extend horizon by (minutes) <input id="resume-extend" type="number" min="1" value="720"></label>
    </div>
    <div class="modal-actions">
      <button id="resume-cancel" class="ghost">Cancel</button>
      <button id="resume-go" class="primary">Resume</button>
    </div>`);
  $('resume-cancel').onclick = closeModal;
  $('resume-go').onclick = async () => {
    const ext = Number($('resume-extend').value);
    if (!Number.isFinite(ext) || ext <= 0) { toast('Extend minutes must be a positive number', 'error'); return; }
    const btn = $('resume-go');
    btn.disabled = true; btn.textContent = 'Resuming…';
    try {
      await api(`/api/run/${encodeURIComponent(s.id)}/resume`, { method: 'POST', body: JSON.stringify({ extend_minutes: ext }) });
      closeModal();
      toast(`Resumed ${s.id} to ${s.end_minute + ext} minutes`, 'ok');
      await refreshRuns();
      await selectRun(s.id);
    } catch (e) {
      btn.disabled = false; btn.textContent = 'Resume';
      toast(`Resume failed: ${e.message}`, 'error', 8000);
    }
  };
}

function openBranchDialog() {
  const doc = state.run;
  const s = doc.summary;
  const scene = doc.scene;
  const policyRows = scene && scene.policies
    ? scene.policies.map(p => `<div class="metric-row"><span class="mk">${esc(p.name)}</span><span class="mv">${esc(fmtVal(p.value))} <span class="muted">[${esc(p.min_value)}, ${esc(p.max_value)}]</span></span></div>`).join('')
    : '<div class="muted">No policy metadata.</div>';
  const defaultAt = currentTime();
  openModal('Branch from checkpoint', `
    <p>Restores a checkpoint of <span class="mono">${esc(s.id)}</span> and writes a new run directory with optional policy changes and scheduled events. The parent run is left untouched.</p>
    <div class="row three">
      <label>Branch at minute <input id="branch-at" type="number" min="0" value="${defaultAt}"></label>
      <label>New end minute <input id="branch-end" type="number" min="1" value="${s.end_minute}"></label>
      <label>New run name <input id="branch-name" type="text" value="${esc(s.id + '-branch')}"></label>
    </div>
    <div class="inspector-section">Policy changes (JSON object: name → value)</div>
    <textarea id="branch-policies" spellcheck="false" placeholder='{"congestion_charge": 8.0, "transit_fare": 1.5}'>{}</textarea>
    <details><summary class="muted">Current policies and bounds</summary>${policyRows}</details>
    <div class="inspector-section">Scheduled events (JSON array)</div>
    <textarea id="branch-events" spellcheck="false" placeholder='[{"at_minute": 720, "type": "flood_event", "data": {"severity": 0.6}}]'>[]</textarea>
    <div class="muted">Run <code>civitas scenario-template --list</code> or see docs for accepted event types and data fields.</div>
    <div class="modal-actions">
      <button id="branch-cancel" class="ghost">Cancel</button>
      <button id="branch-go" class="primary">Create branch</button>
    </div>`);
  $('branch-cancel').onclick = closeModal;
  $('branch-go').onclick = async () => {
    let policies, events;
    try {
      policies = JSON.parse($('branch-policies').value || '{}');
      if (!policies || typeof policies !== 'object' || Array.isArray(policies)) throw new Error('policies must be a JSON object');
    } catch (e) { toast(`Policy changes: ${e.message}`, 'error'); return; }
    try {
      events = JSON.parse($('branch-events').value || '[]');
      if (!Array.isArray(events)) throw new Error('events must be a JSON array');
    } catch (e) { toast(`Scheduled events: ${e.message}`, 'error'); return; }
    const at = Number($('branch-at').value), end = Number($('branch-end').value);
    if (!Number.isFinite(at) || at < 0) { toast('Branch minute must be a non-negative number', 'error'); return; }
    if (!Number.isFinite(end) || end < 0) { toast('End minute must be non-negative', 'error'); return; }
    const btn = $('branch-go');
    btn.disabled = true; btn.textContent = 'Branching…';
    try {
      const res = await api(`/api/run/${encodeURIComponent(s.id)}/branch`, {
        method: 'POST',
        body: JSON.stringify({ at_minute: at, end_minute: end, policies, events, name: $('branch-name').value || undefined }),
      });
      closeModal();
      toast(`Created branch ${res.run_id}`, 'ok');
      await refreshRuns();
      await selectRun(res.run_id);
    } catch (e) {
      btn.disabled = false; btn.textContent = 'Create branch';
      toast(`Branch failed: ${e.message}`, 'error', 9000);
    }
  };
}

async function runReplay() {
  const s = state.run.summary;
  const btn = $('btn-replay');
  btn.disabled = true; btn.textContent = 'Replaying…';
  try {
    const res = await api(`/api/run/${encodeURIComponent(s.id)}/replay`, { method: 'POST', body: JSON.stringify({ from_checkpoint: false }) });
    openModal('Replay verification', `
      <p><strong style="color:#7ee787">PASS</strong> — re-simulating from the recorded project, scenario, seed and configuration reproduced every metric sample and domain event.</p>
      <pre>${esc(JSON.stringify(res.report, null, 2))}</pre>`);
    toast('Replay passed: outputs are identical', 'ok');
  } catch (e) {
    const report = e.data && e.data.report;
    openModal('Replay verification', `
      <p><strong style="color:#ff6b6b">FAIL</strong> — ${esc(e.message)}</p>
      ${report ? `<pre>${esc(JSON.stringify(report, null, 2))}</pre>` : ''}`);
    toast('Replay failed', 'error');
  } finally {
    btn.disabled = false; btn.textContent = 'Replay';
  }
}

function openCompareDialog() {
  const s = state.run.summary;
  const others = state.runs.filter(r => r.id !== s.id);
  const options = others.map(r => `<option value="${esc(r.id)}">${esc(r.id)} — ${esc(r.name)} (${esc(r.scenario || 'no scenario')}, t=${r.final_sim_time || r.end_minute})</option>`).join('');
  openModal('Compare runs', `
    <p>Compare <span class="mono">${esc(s.id)}</span> (left) against another run (right) field by field.</p>
    <div class="row">
      <label>Other run <select id="compare-other">${options || '<option value="">(no other runs)</option>'}</select></label>
      <label class="checkbox"><input id="compare-history" type="checkbox" checked> Include domain events</label>
    </div>
    <div id="compare-result"></div>
    <div class="modal-actions">
      <button id="compare-cancel" class="ghost">Close</button>
      <button id="compare-go" class="primary" ${others.length ? '' : 'disabled'}>Compare</button>
    </div>`);
  $('compare-cancel').onclick = closeModal;
  $('compare-go').onclick = async () => {
    const other = $('compare-other').value;
    if (!other) return;
    const btn = $('compare-go');
    btn.disabled = true; btn.textContent = 'Comparing…';
    try {
      const res = await api(`/api/run/${encodeURIComponent(s.id)}/compare`, {
        method: 'POST',
        body: JSON.stringify({ other, include_history: $('compare-history').checked }),
      });
      const c = res.comparison || {};
      const badge = c.identical
        ? '<p><strong style="color:#7ee787">IDENTICAL</strong> — all compared records match.</p>'
        : `<p><strong style="color:#ff6b6b">DIFFERENT</strong> — ${esc((c.first_divergence && c.first_divergence.description) || 'first divergence found')}</p>`;
      $('compare-result').innerHTML = badge + `<pre>${esc(JSON.stringify(c, null, 2))}</pre>`;
    } catch (e) {
      $('compare-result').innerHTML = `<div class="message error">${esc(e.message)}</div>`;
    } finally {
      btn.disabled = false; btn.textContent = 'Compare';
    }
  };
}

// ---------------------------------------------------------------------------
// New run panel

function parseEditorJson(text, label) {
  const trimmed = text.trim();
  if (!trimmed) return null;
  try {
    return JSON.parse(trimmed);
  } catch (e) {
    throw new Error(`${label} is not valid JSON: ${e.message}`);
  }
}

function showRunMessage(html, kind) {
  const m = $('run-message');
  m.className = `message ${kind || ''}`;
  m.innerHTML = html;
  m.classList.remove('hidden');
}

async function validateEditor() {
  let project, scenario;
  try {
    project = parseEditorJson($('project-input').value, 'Project');
    if (!project) throw new Error('Project JSON is empty');
    scenario = parseEditorJson($('scenario-input').value, 'Scenario');
  } catch (e) {
    showRunMessage(esc(e.message), 'error');
    return null;
  }
  try {
    const res = await api('/api/validate', { method: 'POST', body: JSON.stringify({ project, scenario }) });
    if (res.valid) {
      const c = res.city || {};
      showRunMessage(`Valid: ${esc(c.name)} — ${c.parcels} parcels, ${c.nodes} nodes, ${c.edges} edges, ${c.services} services, ${c.scheduled_events} scheduled events, seed ${c.seed}, default end ${c.default_end_minute} min.` +
        (res.diagnostics && res.diagnostics.length ? `<div style="margin-top:6px">${diagnosticsHtml(res.diagnostics)}</div>` : ''), 'ok');
    } else {
      showRunMessage(`Invalid project:<div style="margin-top:6px">${diagnosticsHtml(res.diagnostics)}</div>`, 'error');
    }
    return res;
  } catch (e) {
    const diags = e.data && e.data.diagnostics;
    showRunMessage(`${esc(e.message)}${diags ? `<div style="margin-top:6px">${diagnosticsHtml(diags)}</div>` : ''}`, 'error');
    return null;
  }
}

async function submitRun() {
  let project, scenario;
  try {
    project = parseEditorJson($('project-input').value, 'Project');
    if (!project) throw new Error('Project JSON is empty');
    scenario = parseEditorJson($('scenario-input').value, 'Scenario');
  } catch (e) {
    showRunMessage(esc(e.message), 'error');
    return;
  }
  const payload = { project };
  if (scenario) payload.scenario = scenario;
  const name = $('run-name').value.trim();
  if (name) payload.name = name;
  const seed = $('run-seed').value.trim();
  if (seed !== '') payload.seed = Number(seed);
  const end = $('run-end').value.trim();
  if (end !== '') payload.end_minute = Number(end);
  payload.backend = $('run-backend').value || 'cpu';
  if ($('run-no-checkpoints').checked) payload.no_checkpoints = true;
  if ((payload.seed !== undefined && !Number.isFinite(payload.seed)) || (payload.end_minute !== undefined && !Number.isFinite(payload.end_minute))) {
    showRunMessage('Seed and end minute must be numbers.', 'error');
    return;
  }
  const btn = $('btn-run');
  btn.disabled = true;
  const original = btn.textContent;
  btn.textContent = 'Running…';
  showRunMessage('Running simulation…', '');
  try {
    const res = await api('/api/run', { method: 'POST', body: JSON.stringify(payload) });
    const s = res.summary || {};
    showRunMessage(`Completed <span class="mono">${esc(res.run_id)}</span> — ${s.final_sim_time} min, ${(res.manifest.result || {}).metrics_samples || 0} metric samples, state ${esc(shortHash(s.final_state_hash))}.`, 'ok');
    toast(`Run ${res.run_id} completed`, 'ok');
    await refreshRuns();
    await selectRun(res.run_id);
  } catch (e) {
    const diags = e.data && e.data.diagnostics;
    showRunMessage(`Run failed: ${esc(e.message)}${diags ? `<div style="margin-top:6px">${diagnosticsHtml(diags)}</div>` : ''}`, 'error');
    toast(`Run failed: ${e.message}`, 'error', 7000);
  } finally {
    btn.disabled = false;
    btn.textContent = original;
  }
}

// ---------------------------------------------------------------------------
// Playback & events

function stopPlay() {
  state.playing = false;
  if (state.playTimer) { clearInterval(state.playTimer); state.playTimer = null; }
  const b = $('btn-play');
  if (b) b.textContent = '▶ Play';
}

function togglePlay() {
  if (!state.run || !(state.run.metrics || []).length) return;
  if (state.playing) { stopPlay(); return; }
  const metrics = state.run.metrics;
  if (state.timeIndex >= metrics.length - 1) state.timeIndex = 0;
  state.playing = true;
  $('btn-play').textContent = '⏸ Pause';
  updateTimeline();
  state.playTimer = setInterval(() => {
    const total = state.run.metrics.length;
    if (state.timeIndex >= total - 1) { stopPlay(); return; }
    state.timeIndex++;
    updateTimeline();
    if (state.timeIndex >= total - 1) stopPlay();
  }, 420);
}

function stepTime(delta) {
  if (!state.run) return;
  const total = (state.run.metrics || []).length;
  if (!total) return;
  const next = Math.max(0, Math.min(total - 1, state.timeIndex + delta));
  if (next === state.timeIndex) return;
  stopPlay();
  state.timeIndex = next;
  updateTimeline();
}

function bindEvents() {
  $('template-select').addEventListener('change', (e) => loadCityTemplate(e.target.value));
  $('scenario-template-select').addEventListener('change', (e) => loadScenarioTemplate(e.target.value));
  $('btn-refresh-runs').addEventListener('click', refreshRuns);
  $('btn-validate').addEventListener('click', validateEditor);
  $('btn-run').addEventListener('click', submitRun);

  $('modal-close').addEventListener('click', closeModal);
  $('modal').addEventListener('click', (e) => { if (e.target === $('modal')) closeModal(); });
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && !$('modal').classList.contains('hidden')) { closeModal(); return; }
    const tag = (e.target && e.target.tagName) || '';
    if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT') return;
    if (e.key === 'ArrowLeft') { stepTime(-1); e.preventDefault(); }
    if (e.key === 'ArrowRight') { stepTime(1); e.preventDefault(); }
    if (e.key === ' ') { if (state.run) { togglePlay(); e.preventDefault(); } }
  });

  $('time-slider').addEventListener('input', (e) => {
    stopPlay();
    state.timeIndex = Number(e.target.value);
    updateTimeline();
  });
  $('metric-select').addEventListener('change', (e) => {
    state.metricKey = e.target.value;
    drawChart();
  });
  $('btn-play').addEventListener('click', togglePlay);
  $('history-filter').addEventListener('input', renderHistory);
  $('logs-level').addEventListener('change', renderLogs);

  $('btn-resume').addEventListener('click', openResumeDialog);
  $('btn-branch').addEventListener('click', openBranchDialog);
  $('btn-replay').addEventListener('click', runReplay);
  $('btn-compare').addEventListener('click', openCompareDialog);
  $('btn-clear-inspector').addEventListener('click', clearInspector);

  mapCanvas.addEventListener('mousemove', onMapMove);
  mapCanvas.addEventListener('mouseleave', onMapLeave);
  mapCanvas.addEventListener('click', onMapClick);

  for (const id of ['toggle-entities', 'toggle-labels', 'toggle-services']) {
    $(id).addEventListener('change', drawMap);
  }
  window.addEventListener('resize', () => { resizeMap(); drawMap(); drawChart(); });
}

document.addEventListener('DOMContentLoaded', init);
