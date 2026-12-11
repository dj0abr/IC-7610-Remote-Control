import {locale, translate} from '/i18n.js';

const referenceHz = 14000000;
export const experiments = {
  calibration: {name: 'Pegelkalibrierung und Rauschzahl', frequency: 14.050, level: -80},
  linearity: {name: 'Linearität und Kompression', frequency: 14.050, level: -100},
  response: {name: 'Frequenzgang', frequency: 14.000, level: -80},
  image: {name: 'Spiegelfrequenzunterdrückung', frequency: 14.200, level: -60},
};

const measured = run => run?.tone_status === 'measured' && Number.isFinite(run.signal_dbfs);
const profileKey = run => [run.preamp, run.attenuator_db, run.ip_plus].join('/');
const reliable = run => measured(run) && run.fixed_level && !run.clip_count && run.snr_db >= 30;

export function valueText(value, digits = 1, unit = '') {
  return Number.isFinite(value)
    ? new Intl.NumberFormat(locale, {maximumFractionDigits: digits}).format(value) + (unit ? ' ' + unit : '')
    : '—';
}

export function profileText(run) {
  return `P.AMP ${run.preamp || translate('Aus')} · ATT ${run.attenuator_db} dB · IP+ ${translate(run.ip_plus ? 'Ein' : 'Aus')}`;
}

export function toneState(run) {
  if (run.skipped) return translate('Vom Gerät nicht bestätigt');
  if (run.tone_status === 'dc') return translate('DC-Punkt');
  if (run.tone_status === 'nyquist') return translate('Nyquist-Grenze');
  if (run.tone_status === 'unstable') return translate('Träger nicht phasenstabil');
  if (run.tone_status === 'below_limit') return Number.isFinite(run.limit_dbfs)
    ? `< ${valueText(run.limit_dbfs, 1, 'dBFS')}` : translate('Unter Messgrenze');
  if (run.clip_count) return translate('I/Q-Vollaussteuerung');
  if (measured(run) && !run.fixed_level) return translate('RF-Gain/AGC nicht bestätigt');
  if (measured(run) && !(run.snr_db >= 30)) return translate('SNR unter 30 dB');
  return measured(run) ? translate('Gemessen') : '—';
}

export function calibrationRows(rawRuns, jobs) {
  const tones = jobs.find(job => job.mode === 'calibration')?.runs ?? [];
  const noise = new Map(rawRuns.filter(run => run.center_hz === referenceHz && run.result)
    .map(run => [profileKey(run), run.result]));
  return tones.map(run => {
    const raw = noise.get(profileKey(run));
    const k = reliable(run) ? run.signal_dbfs - run.generator_dbm : null;
    const matched = raw?.fixed_level && raw.antenna === run.antenna && Number.isFinite(raw.noise_density_dbfs_hz);
    const density = Number.isFinite(k) && matched ? raw.noise_density_dbfs_hz - k : null;
    return {
      run, k, density, nf: Number.isFinite(density) ? density + 174 : null,
      noiseKHz: Number.isFinite(density) ? density + 30 : null,
      state: Number.isFinite(k) && !matched ? translate('Keine passende 50-Ω-Referenz') : toneState(run),
    };
  });
}

function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  const mid = Math.floor(sorted.length / 2);
  return sorted.length % 2 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
}

export function linearityCurves(jobs) {
  const groups = new Map();
  for (const job of jobs.filter(job => job.mode === 'linearity')) {
    for (const run of job.runs) {
      const key = profileKey(run);
      if (!groups.has(key)) groups.set(key, []);
      groups.get(key).push({...run, generator_dbm: run.generator_dbm ?? job.level});
    }
  }
  return [...groups.values()].map(runs => {
    runs.sort((a, b) => a.generator_dbm - b.generator_dbm);
    const usable = runs.filter(reliable);
    const initial = usable.slice(0, 3);
    const gain = initial.length === 3 && initial[2].generator_dbm - initial[0].generator_dbm >= 2
      ? median(initial.map(run => run.signal_dbfs - run.generator_dbm)) : null;
    let last = null;
    let bracket = null;
    for (const run of usable) {
      const delta = Number.isFinite(gain) ? run.signal_dbfs - run.generator_dbm - gain : null;
      if (delta !== null && delta <= -1 && last !== null) {
        bracket = [last, run.generator_dbm];
        break;
      }
      last = run.generator_dbm;
    }
    const clip = runs.find(run => run.clip_count > 0)?.generator_dbm ?? null;
    return {runs, profile: runs[0], gain, last, bracket, clip};
  });
}

export function compressionText(curve) {
  if (curve.bracket) return translate('{low} bis {high} dBm', {low: valueText(curve.bracket[0]), high: valueText(curve.bracket[1])});
  return Number.isFinite(curve.gain) && Number.isFinite(curve.last) ? `> ${valueText(curve.last, 1, 'dBm')}` : '—';
}

function crossing(points) {
  let previous;
  for (const next of points) {
    if (previous && previous.y >= -3 && next.y < -3) {
      return previous.x + (next.x - previous.x) * (-3 - previous.y) / (next.y - previous.y);
    }
    previous = next;
  }
  return null;
}

export function responseCurves(jobs) {
  return jobs.filter(job => job.mode === 'response').map(job => {
    const runs = [...job.runs].sort((a, b) => b.center_hz - a.center_hz);
    const nearCenter = runs.filter(run => measured(run) && !run.clip_count && Math.abs(run.offset_hz) <= 50000);
    const reference = nearCenter.length ? median(nearCenter.map(run => run.signal_dbfs)) : null;
    const points = Number.isFinite(reference) ? runs.flatMap(run => {
      if (measured(run)) return [{x: run.offset_hz / 1000, y: run.signal_dbfs - reference}];
      if (run.tone_status === 'below_limit' && Number.isFinite(run.limit_dbfs)) {
        return [{x: run.offset_hz / 1000, y: run.limit_dbfs - reference, limit: true}];
      }
      return [];
    }) : [];
    const real = points.filter(point => !point.limit);
    const low = crossing(real.filter(point => point.x < 0).reverse());
    const high = crossing(real.filter(point => point.x > 0));
    const central = real.filter(point => Math.abs(point.x) <= 500);
    const byOffset = new Map(central.map(point => [point.x, point.y]));
    const pairs = central.filter(point => point.x > 0 && byOffset.has(-point.x));
    return {
      job, runs, reference, points, low, high,
      bandwidth: Number.isFinite(low) && Number.isFinite(high) ? high - low : null,
      ripple: central.length >= 2 && central[0].x <= -500 && central.at(-1).x >= 500
        ? Math.max(...central.map(point => point.y)) - Math.min(...central.map(point => point.y)) : null,
      symmetry: pairs.length ? Math.max(...pairs.map(point => Math.abs(point.y - byOffset.get(-point.x)))) : null,
    };
  });
}

export function imageText(run) {
  if (Number.isFinite(run.irr_db)) return valueText(run.irr_db, 1, 'dB');
  if (Number.isFinite(run.irr_lower_db)) return `> ${valueText(run.irr_lower_db, 1, 'dB')}`;
  return '—';
}

export function drawGeneratorChart(canvas, series, {xLabel, yLabel, xRange, paper = false}) {
  const ctx = canvas.getContext('2d');
  const width = canvas.width;
  const height = canvas.height;
  const all = series.flatMap(line => line.points);
  ctx.fillStyle = paper ? '#fff' : '#17242f';
  ctx.fillRect(0, 0, width, height);
  if (!all.length) return;
  const [xMin, xMax] = xRange;
  const extrema = all.map(point => point.y);
  const lo = Math.min(...extrema);
  const hi = Math.max(...extrema);
  const step = Math.max(5, Math.ceil((hi - lo) / 25) * 5);
  const yMin = Math.floor((lo - 1) / step) * step;
  const yMax = Math.ceil((hi + 1) / step) * step;
  const left = 79, right = width - 25, top = 29, bottom = height - 58;
  const x = value => left + (value - xMin) * (right - left) / (xMax - xMin);
  const y = value => bottom - (value - yMin) * (bottom - top) / (yMax - yMin);
  const ink = paper ? '#283c49' : '#d6e5ec';
  ctx.fillStyle = ink;
  ctx.font = '17px system-ui, sans-serif';
  ctx.textAlign = 'right';
  for (let value = yMin; value <= yMax; value += step) {
    ctx.strokeStyle = paper ? '#bcced7' : '#405a68';
    ctx.beginPath();
    ctx.moveTo(left, y(value));
    ctx.lineTo(right, y(value));
    ctx.stroke();
    ctx.fillText(valueText(value, 0), left - 8, y(value) + 5);
  }
  ctx.textAlign = 'center';
  for (let index = 0; index <= 6; ++index) {
    const value = xMin + index * (xMax - xMin) / 6;
    ctx.fillText(valueText(value, 0), x(value), bottom + 21);
  }
  ctx.fillText(xLabel, (left + right) / 2, height - 12);
  ctx.textAlign = 'left';
  ctx.fillText(yLabel, left, 20);
  for (const {points, color, dashed, gapAtZero} of series) {
    ctx.strokeStyle = ctx.fillStyle = color;
    ctx.lineWidth = 2.5;
    ctx.setLineDash(dashed ? [8, 6] : []);
    ctx.beginPath();
    let previous;
    for (const point of points) {
      const gap = gapAtZero && previous && (point.x - previous.x > 10.1 || (previous.x < 0 && point.x > 0));
      if (!point.limit && previous && !previous.limit && !gap) {
        ctx.lineTo(x(point.x), y(point.y));
      }
      else ctx.moveTo(x(point.x), y(point.y));
      previous = point;
    }
    ctx.stroke();
    ctx.setLineDash([]);
    for (const point of points) {
      ctx.beginPath();
      if (point.limit) {
        ctx.moveTo(x(point.x) - 4, y(point.y) - 3);
        ctx.lineTo(x(point.x), y(point.y) + 4);
        ctx.lineTo(x(point.x) + 4, y(point.y) - 3);
        ctx.stroke();
      } else {
        ctx.arc(x(point.x), y(point.y), 3, 0, 2 * Math.PI);
        ctx.fill();
      }
    }
  }
}

export function responseSeries(curves, paper = false) {
  return curves.map(curve => ({points: curve.points, dashed: curve.job.digiSel, gapAtZero: true,
    color: curve.job.digiSel ? (paper ? '#aa5c0b' : '#f2bf75') : (paper ? '#00758c' : '#5cd9eb')}));
}

export function linearSeries(curve, paper = false) {
  const observed = {points: curve.runs.filter(measured).map(run => ({x: run.generator_dbm, y: run.signal_dbfs})),
    color: paper ? '#00758c' : '#5cd9eb'};
  return Number.isFinite(curve.gain) ? [observed, {points: observed.points.map(point => ({x: point.x, y: point.x + curve.gain})),
    color: paper ? '#aa5c0b' : '#f2bf75', dashed: true}] : [observed];
}

function fillTable(container, headings, rows) {
  container.hidden = rows.length === 0;
  if (!rows.length) return;
  const table = document.createElement('table');
  const head = table.createTHead().insertRow();
  for (const label of headings) {
    const th = document.createElement('th');
    th.scope = 'col';
    th.textContent = translate(label);
    head.append(th);
  }
  const body = table.createTBody();
  for (const cells of rows) {
    const row = body.insertRow();
    for (const cell of cells) row.insertCell().textContent = cell;
  }
  container.replaceChildren(table);
}

export function createGeneratorPanel(field, data) {
  const panel = field('generator');
  const mode = field('generator-mode');
  const profile = field('generator-profile');
  const canvas = field('generator-chart');
  const detail = field('generator-table');
  const summary = field('generator-summary');
  let chosenProfile = 0;
  let experiment = '';

  function render(preferred) {
    const {raw, jobs} = data();
    const available = Object.keys(experiments).filter(name => jobs.some(job => job.mode === name));
    panel.hidden = !available.length;
    if (panel.hidden) return;
    if (preferred && preferred !== experiment) {
      experiment = preferred;
      chosenProfile = 0;
    }
    if (!available.includes(experiment)) experiment = available[0];
    const test = experiments[experiment];
    mode.replaceChildren(...available.map(name => new Option(translate(experiments[name].name), name)));
    mode.value = experiment;
    field('generator-title').textContent = translate(test.name);
    summary.textContent = '';
    canvas.hidden = true;
    field('generator-chart-label').hidden = true;
    field('generator-profile-label').hidden = true;
    field('generator-points').hidden = true;

    if (experiment === 'calibration') {
      fillTable(detail, ['Profil', 'Träger dBFS', 'K', 'Rauschen dBm/Hz', 'Rauschen dBm / 1 kHz', 'NF dB', 'Status'],
        calibrationRows(raw, jobs).map(item => [profileText(item.run), valueText(item.run.signal_dbfs), valueText(item.k),
          valueText(item.density), valueText(item.noiseKHz), valueText(item.nf), item.state]));
      summary.textContent = translate('Die Eingangswerte und die geschätzte NF gelten für 14,050 MHz und das jeweilige 14-MHz-Profil bei 290 K.');
    } else if (experiment === 'linearity') {
      const curves = linearityCurves(jobs);
      field('generator-profile-label').hidden = !curves.length;
      profile.replaceChildren(...curves.map((curve, index) => new Option(profileText(curve.profile), index)));
      profile.value = chosenProfile;
      const curve = curves[chosenProfile];
      if (!curve) {
        fillTable(detail, [], []);
        return;
      }
      canvas.hidden = false;
      field('generator-chart-label').hidden = false;
      field('generator-chart-label').textContent = translate('Messwerte und lineare Referenz (gestrichelt)');
      drawGeneratorChart(canvas, linearSeries(curve), {
        xLabel: translate('Generator am Eingang (dBm)'), yLabel: 'dBFS', xRange: [-100, -40],
      });
      summary.textContent = translate('1-dB-Kompression {compression} · erste I/Q-Vollaussteuerung {clip}.',
        {compression: compressionText(curve), clip: valueText(curve.clip, 1, 'dBm')});
      fillTable(detail, ['Eingang dBm', 'Träger dBFS', 'Abweichung dB', 'Status'], curve.runs.map(run => [
        valueText(run.generator_dbm), valueText(run.signal_dbfs),
        Number.isFinite(curve.gain) && measured(run) ? valueText(run.signal_dbfs - run.generator_dbm - curve.gain) : '—',
        toneState(run),
      ]));
    } else if (experiment === 'response') {
      const curves = responseCurves(jobs);
      canvas.hidden = !curves.some(curve => curve.points.length);
      field('generator-chart-label').hidden = canvas.hidden;
      field('generator-chart-label').textContent = translate('DIGI-SEL Aus durchgezogen · Ein gestrichelt · Pfeil zeigt obere Pegelgrenze');
      if (!canvas.hidden) drawGeneratorChart(canvas, responseSeries(curves), {
        xLabel: translate('Träger relativ zu SUB (kHz)'), yLabel: translate('Relativpegel (dB)'), xRange: [-960, 960],
      });
      summary.textContent = translate('DC und die beiden Nyquist-Grenzen werden als Messlücken geführt. Das Ergebnis enthält den Einfluss der analogen HF-Filter.');
      fillTable(detail, ['DIGI-SEL', 'Messpunkte', 'Referenz dBFS', '−3-dB-Breite kHz', 'Welligkeit ±500 kHz dB', 'Asymmetrie ±500 kHz dB'],
        curves.map(curve => [translate(curve.job.digiSel ? 'Ein' : 'Aus'), String(curve.runs.length),
          valueText(curve.reference), valueText(curve.bandwidth), valueText(curve.ripple), valueText(curve.symmetry)]));
      field('generator-points').hidden = !curves.length;
      fillTable(field('generator-points-table'), ['DIGI-SEL', 'SUB MHz', 'Offset kHz', 'Relativpegel (dB)', 'Status'],
        curves.flatMap(curve => curve.runs.map(run => {
          const offset = (run.generator_hz ?? 14000000) - run.center_hz;
          const relative = curve.reference === null ? '—' :
            measured(run) ? valueText(run.signal_dbfs - curve.reference) :
            Number.isFinite(run.limit_dbfs) ? `< ${valueText(run.limit_dbfs - curve.reference)}` : '—';
          return [translate(curve.job.digiSel ? 'Ein' : 'Aus'), valueText(run.center_hz / 1e6, 3),
            valueText(offset / 1000), relative, toneState(run)];
        })));
    } else {
      const image = jobs.find(job => job.mode === 'image');
      fillTable(detail, ['Profil', 'Nutzträger dBFS', 'Spiegel dBFS', 'IRR', 'Status'], (image?.runs ?? []).map(run => [
        profileText(run), valueText(run.signal_dbfs),
        Number.isFinite(run.mirror_limit_dbfs) ? `< ${valueText(run.mirror_limit_dbfs)}` : valueText(run.mirror_dbfs),
        imageText(run), toneState(run),
      ]));
      summary.textContent = translate('Der Spiegel wird beim negativen Offset des gemessenen Trägers gesucht. Ein größer-als-Zeichen kennzeichnet eine Untergrenze der IRR.');
    }
  }

  mode.addEventListener('change', () => {
    experiment = mode.value;
    chosenProfile = 0;
    render();
  });
  profile.addEventListener('change', () => { chosenProfile = Number(profile.value); render(); });
  return {render, reset: () => { experiment = ''; chosenProfile = 0; }};
}
