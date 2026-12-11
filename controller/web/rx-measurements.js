import {locale, setMessage, translate} from '/i18n.js';
import {createGeneratorPanel, experiments, linearityCurves} from '/rx-generator.js';

export function number(value, digits = 1, unit = '') {
  return Number.isFinite(value)
    ? new Intl.NumberFormat(locale, {maximumFractionDigits: digits}).format(value) + (unit ? ' ' + unit : '')
    : '—';
}

export function settings(run) {
  return [run.preamp ? String(run.preamp) : translate('Aus'), number(run.attenuator_db, 0, 'dB'),
    translate(run.ip_plus ? 'Ein' : 'Aus')];
}

export function describeCarrier(correction) {
  if (correction.status === 'removed') {
    return translate('Abgezogener Träger bei {frequency} mit {level}.', {
      frequency: number(correction.carrier_hz, 2, 'Hz'),
      level: number(correction.carrier_dbfs, 1, 'dBFS'),
    });
  }
  return translate(correction.status === 'unstable'
    ? 'Bei {frequency} ließ sich kein stabiler Träger rekonstruieren.'
    : 'Um {frequency} wurde kein ausreichend starker Träger gefunden.',
  {frequency: number(correction.nominal_hz, 2, 'Hz')});
}

const darkPlot = {axis: '#7e97a9', text: '#c9dae6', points: '#5cd9eb9e', marker: '#f2bf75', i: '#5cd9eb', q: '#f2bf75'};
export const paperPlot = {background: '#ffffff', axis: '#50616f', text: '#263846', points: '#006f8a9e',
  marker: '#b04e0e', i: '#0083a2', q: '#be631d'};

function plot(canvas, colors) {
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, canvas.width, canvas.height);
  if (colors.background) {
    ctx.fillStyle = colors.background;
    ctx.fillRect(0, 0, canvas.width, canvas.height);
  }
  ctx.strokeStyle = colors.axis;
  ctx.fillStyle = colors.text;
  ctx.font = '17px system-ui, sans-serif';
  return ctx;
}

function line(ctx, x1, y1, x2, y2) {
  ctx.beginPath();
  ctx.moveTo(x1, y1);
  ctx.lineTo(x2, y2);
  ctx.stroke();
}

export function drawCloud(canvas, run, colors = darkPlot) {
  const ctx = plot(canvas, colors);
  const x = canvas.width / 2;
  const y = canvas.height / 2 - 7;
  const radius = y - 25;
  const scale = radius / (run.histogram_peak * 1.05);
  line(ctx, x - radius - 7, y, x + radius + 7, y);
  line(ctx, x, y - radius - 7, x, y + radius + 7);
  ctx.textAlign = 'center';
  ctx.fillText('Q [LSB]', x + 38, y - radius - 3);
  ctx.fillText('I [LSB]', x + radius + 50, y + 6);
  ctx.fillText(number(-run.histogram_peak, 0), x - radius, y + radius + 32);
  ctx.fillText('0', x, y + radius + 32);
  ctx.fillText(number(run.histogram_peak, 0), x + radius, y + radius + 32);
  ctx.fillStyle = colors.points;
  for (const [i, q] of run.points) {
    ctx.beginPath();
    ctx.arc(x + i * scale, y - q * scale, 2.4, 0, 2 * Math.PI);
    ctx.fill();
  }
  ctx.strokeStyle = colors.marker;
  const meanX = x + run.dc_i * scale;
  const meanY = y - run.dc_q * scale;
  line(ctx, meanX - 8, meanY, meanX + 8, meanY);
  line(ctx, meanX, meanY - 8, meanX, meanY + 8);
}

export function drawHistogram(canvas, run, colors = darkPlot) {
  const ctx = plot(canvas, colors);
  const left = 68;
  const right = canvas.width - 35;
  const top = 33;
  const bottom = canvas.height - 44;
  const width = (right - left) / run.histogram_i.length;
  const max = Math.max(1, ...run.histogram_i, ...run.histogram_q);
  ctx.textAlign = 'center';
  ctx.fillText(translate('Häufigkeit'), left + 10, top - 12);
  ctx.fillText(number(-run.histogram_peak, 0), left, bottom + 24);
  ctx.fillText('0', (left + right) / 2, bottom + 24);
  ctx.fillText(number(run.histogram_peak, 0), right, bottom + 24);
  ctx.textAlign = 'right';
  ctx.fillText(number(max, 0), left - 6, top + 8);
  line(ctx, left, top, left, bottom);
  line(ctx, left, bottom, right, bottom);
  for (const [counts, color, side] of [[run.histogram_i, colors.i, 0], [run.histogram_q, colors.q, 0.5]]) {
    ctx.fillStyle = color;
    counts.forEach((value, index) => {
      const height = (bottom - top) * value / max;
      ctx.fillRect(left + (index + side) * width, bottom - height, width * 0.44, height);
    });
  }
}

function row(values) {
  const element = document.createElement('tr');
  for (const value of values) {
    element.insertCell().textContent = value;
  }
  return element;
}

export function createRxMeasurements(send, onProtectionChange) {
  const field = name => document.getElementById('rx-measurements' + (name ? '-' + name : ''));
  const dialog = field();
  const start = field('start');
  const cancel = field('cancel');
  const skip = field('skip');
  const heading = field('stage');
  const calibrationLevel = field('calibration-level');
  const close = field('close');
  const status = field('status');
  const progress = field('progress');
  const frequency = field('frequency');
  const download = field('download');
  const reportStatus = field('report-status');
  const runs = new Map();
  let selected = null;
  let selectedFrequency = null;
  let plannedFrequencies = [];
  let started;
  let reportUrl;
  let revision = 0;
  let nextId = 0;
  let pending = 0;
  let pendingKind = '';
  let timeout;
  let cancelling = false;
  let connected = false;
  let locked = false;
  let antenna = -1;
  let stage = 'intro';
  let measurement = null;
  let baselineError = '';
  let generatorJob = null;
  let generatorJobs = [];
  const generator = createGeneratorPanel(field, () => ({raw: [...runs.values()], jobs: generatorJobs}));

  function showStatus(text = '', error = false) {
    setMessage(status, text);
    status.hidden = !text;
    status.classList.toggle('setting-error', error);
  }

  function renderCorrection(run) {
    const corrected = run.correction;
    field('raw-title').hidden = !corrected;
    field('correction').hidden = !corrected;
    if (!corrected) return;

    field('carrier').textContent = describeCarrier(corrected);
    field('corrected-data').hidden = corrected.status !== 'removed';
    if (corrected.status !== 'removed') return;

    field('rms-before').textContent = number(run.result.rms_dbfs, 1, 'dBFS');
    field('rms-after').textContent = number(corrected.rms_dbfs, 1, 'dBFS');
    const drop = Number.isFinite(run.result.rms_dbfs) && Number.isFinite(corrected.rms_dbfs)
      ? run.result.rms_dbfs - corrected.rms_dbfs : null;
    field('rms-drop').textContent = number(drop, 1, 'dB');
    drawCloud(field('corrected-cloud'), corrected);
    drawHistogram(field('corrected-histogram'), corrected);
  }

  function renderDetails() {
    const run = runs.get(selected);
    field('detail').hidden = !run?.result;
    if (!run?.result) return;

    const data = run.result;
    const [preamp, att, ipPlus] = settings(run);
    field('detail-title').textContent = `P.AMP ${preamp} · ATT ${att} · IP+ ${ipPlus}`;
    field('meta').textContent = translate('SUB {center} · {seconds} s · {span} kHz ausgewertet · FFT-Raster {bin} Hz', {
      center: number(data.center_hz / 1e6, 6, 'MHz'),
      seconds: number(data.sample_count / data.sample_rate, 1),
      span: number(data.span_hz / 1000),
      bin: number(data.bin_hz, 2),
    });
    for (const [name, value, digits, unit] of [
      ['noise', data.noise_floor_dbfs, 1, 'dBFS'], ['rms', data.rms_dbfs, 1, 'dBFS'],
      ['dci', data.dc_i, 3, 'LSB'], ['dcq', data.dc_q, 3, 'LSB'],
      ['amplitude', data.amplitude_db, 3, 'dB'], ['phase', data.phase_deg, 3, '°'],
    ]) {
      field(name).textContent = number(value, digits, unit);
    }
    drawCloud(field('cloud'), data);
    drawHistogram(field('histogram'), data);
    field('spur-note').textContent = translate(data.spurs.length
      ? 'Bis zu 12 stärkste Störlinien ab {margin} dB über dem lokalen Rauschboden.'
      : 'Keine Störlinie ab {margin} dB über dem lokalen Rauschboden gefunden.', {margin: data.spur_margin_db});
    field('spur-table').hidden = data.spurs.length === 0;
    field('spurs').replaceChildren(...data.spurs.map(spur => row([
      number(data.center_hz + spur.offset_hz, 0, 'Hz'), number(spur.offset_hz, 1, 'Hz'),
      number(spur.dbfs, 1, 'dBFS'), number(spur.above_floor_db, 1, 'dB'),
    ])));
    renderCorrection(run);
  }

  function renderRuns() {
    field('results').hidden = runs.size === 0;
    const frequencies = [...new Set([...runs.values()].map(run => run.center_hz))];
    selectedFrequency ??= frequencies[0] ?? null;
    frequency.replaceChildren(...frequencies.map(hz => new Option(number(hz / 1e6, 6, 'MHz'), hz)));
    frequency.value = selectedFrequency;
    const visible = [...runs].filter(([, run]) => run.center_hz === selectedFrequency);
    if (!visible.some(([step]) => step === selected)) {
      selected = visible.find(([, run]) => run.result)?.[0] ?? null;
    }
    const focused = document.activeElement?.dataset.rxStep;
    const rows = visible.map(([step, run]) => {
      const item = row([...settings(run), number(run.result?.noise_floor_dbfs, 1, 'dBFS')]);
      const cell = item.insertCell();
      if (run.result) {
        const button = document.createElement('button');
        button.type = 'button';
        button.className = 'small-button';
        button.dataset.rxStep = step;
        button.textContent = translate('Anzeigen');
        button.setAttribute('aria-pressed', String(step === selected));
        button.addEventListener('click', () => {
          selected = step;
          renderRuns();
          field('detail-title').scrollIntoView({block: 'nearest'});
        });
        cell.append(button);
      } else {
        cell.textContent = translate(run.skipped ? 'Vom Gerät nicht bestätigt' : '—');
      }
      item.toggleAttribute('data-selected', step === selected);
      return item;
    });
    field('runs').replaceChildren(...rows);
    if (focused !== undefined) {
      field('runs').querySelector(`[data-rx-step="${focused}"]`)?.focus({preventScroll: true});
    }
    renderDetails();
  }

  function showReportStatus(text = '', error = false) {
    setMessage(reportStatus, text);
    reportStatus.classList.toggle('setting-error', error);
    reportStatus.hidden = !text;
  }

  function resetReport() {
    if (reportUrl) {
      URL.revokeObjectURL(reportUrl);
      reportUrl = undefined;
    }
    download.removeAttribute('href');
    download.hidden = true;
    showReportStatus();
  }

  async function prepareReport() {
    const records = [...runs.values()];
    if (!records.some(run => run.result || run.skipped)) return;
    const job = ++revision;
    const finished = new Date();
    const frequencies = plannedFrequencies;
    const startTime = started;
    showReportStatus('PDF-Bericht wird erstellt …');
    try {
      const {buildRxReport} = await import('/rx-report.js');
      const report = await buildRxReport({records, frequencies, started: startTime, finished, error: baselineError,
        generatorJobs: [...generatorJobs]});
      if (job === revision) {
        if (reportUrl) URL.revokeObjectURL(reportUrl);
        reportUrl = URL.createObjectURL(report);
        download.href = reportUrl;
        download.download = `kmcontrol-rx-${finished.toISOString().slice(0, 19).replaceAll(':', '-')}.pdf`;
        download.hidden = false;
        showReportStatus();
      }
    } catch (problem) {
      console.error(problem);
      if (job === revision) showReportStatus('PDF-Bericht konnte nicht erstellt werden.', true);
    }
  }

  function renderGuide(focus = false) {
    let title, prompt, details, confirm, skipLabel;
    switch (stage) {
      case 'intro':
        title = 'Sendeschutz vorbereiten';
        prompt = 'Lass den IC-7610 auf Empfang. Der Assistent schaltet TX Inhibit ein und prüft 0 % Sendeleistung auf MAIN und SUB.';
        confirm = 'Empfang bereit · Sendeschutz prüfen';
        break;
      case 'load':
        title = '50-Ω-Abschluss anschließen';
        prompt = translate('Prüfe die Anzeige INH am IC-7610. Schließe dann den 50-Ω-Abschluss an {port} an.', {port: portName()});
        details = 'Die Messreihe misst bei 1,8 · 3,5 · 7 · 14 · 28 · 50 MHz mit P.AMP, ATT (0/6 dB) und IP+. DIGI-SEL bleibt während der Messung aus.';
        confirm = 'Abschluss angeschlossen · Messreihe starten';
        break;
      case 'generator-offer':
        title = '50-Ω-Messreihe abgeschlossen';
        prompt = 'Der Abschluss kann bis zum nächsten Schritt angeschlossen bleiben. Für die folgenden Messungen wird ein HF-Generator benötigt.';
        confirm = 'Mit Generator fortfahren';
        break;
      case 'generator-connect':
        title = 'Generator anschließen';
        prompt = translate('Prüfe die Anzeige INH und schalte den HF-Ausgang des Generators aus. Ersetze den 50-Ω-Abschluss an {port} durch den Generator.', {port: portName()});
        confirm = 'Generator angeschlossen · HF-Ausgang aus';
        break;
      case 'generator-measure': {
        const test = experiments[measurement.mode];
        title = translate(test.name);
        if (measurement.mode === 'response') {
          title += ' · DIGI-SEL ' + translate(measurement.digiSel ? 'Ein' : 'Aus');
          details = 'Der Assistent stimmt SUB automatisch ab und stellt DIGI-SEL ein.';
        } else if (measurement.mode === 'linearity' && measurement.fine) {
          details = 'Feinmessung im Bereich der 1-dB-Kompression.';
        }
        prompt = translate('Prüfe INH und schalte den HF-Ausgang aus. Stelle {frequency} MHz und {level} dBm am Eingang {port} ein. Schalte dann den HF-Ausgang mit einem unmodulierten Träger ein.', {
          frequency: test.frequency.toLocaleString(locale, {minimumFractionDigits: 3}),
          level: number(measurement.mode === 'calibration' ? calibrationLevel.valueAsNumber : measurement.level, 1),
          port: portName(),
        });
        confirm = 'Generator eingestellt · Messen';
        skipLabel = 'Diesen Abschnitt überspringen';
        break;
      }
      case 'cleanup':
        title = 'Messaufbau entfernen';
        prompt = 'Schalte den HF-Ausgang des Generators aus, falls er verwendet wurde. Entferne Generator oder 50-Ω-Abschluss und stelle den normalen Antennenanschluss wieder her.';
        details = 'Der Assistent setzt TX Inhibit nach deiner Bestätigung auf den vorherigen Zustand zurück. RF POWER bleibt bei 0 %.';
        confirm = 'Messaufbau entfernt · Sendeschutz zurücksetzen';
        break;
      case 'complete':
        title = 'RX-Messassistent beendet';
        prompt = [...runs.values()].some(run => run.result || run.skipped)
          ? 'Die erfassten Ergebnisse stehen hier und im PDF-Bericht zur Verfügung.'
          : 'Der Sendeschutz wurde zurückgesetzt.';
        confirm = 'Neue RX-Messreihe vorbereiten';
        break;
    }
    setMessage(heading, title);
    setMessage(field('prompt'), prompt);
    setMessage(field('description'), details ?? '');
    field('description').hidden = !details;
    setMessage(start, confirm ?? '');
    start.hidden = Boolean(pending) || !confirm;
    start.disabled = !connected || (stage === 'generator-measure' && measurement.mode === 'calibration' &&
      !calibrationLevel.checkValidity());
    field('calibration-label').hidden = stage !== 'generator-measure' || measurement.mode !== 'calibration';
    calibrationLevel.disabled = Boolean(pending);
    setMessage(skip, skipLabel ?? '');
    skip.hidden = Boolean(pending) || !skipLabel;
    skip.disabled = !connected;
    setMessage(cancel, pendingKind === 'measure' ? 'Messung abbrechen' : 'Messreihe beenden');
    cancel.hidden = pending ? pendingKind !== 'measure' : !locked || stage === 'cleanup';
    cancel.disabled = cancelling;
    close.hidden = Boolean(pending) || locked;
    if (focus && dialog.open) {
      heading.focus();
      dialog.scrollTop = 0;
    }
  }

  function portName() {
    return antenna % 2 ? 'RX ANT IN' : `ANT ${Math.floor(antenna / 2) + 1}`;
  }

  function go(next) {
    stage = next;
    renderGuide(true);
  }

  function generatorStep(mode, level = experiments[mode].level, digiSel = false, fine = false) {
    measurement = {mode, level, digiSel, fine};
    go('generator-measure');
  }

  function nextFineLevel() {
    const measured = new Set(generatorJobs.filter(job => job.mode === 'linearity' && !job.error).map(job => job.level));
    const remaining = new Set();
    for (const curve of linearityCurves(generatorJobs.filter(job => !job.error))) {
      if (!curve.bracket) continue;
      const [low, high] = curve.bracket;
      for (let level = Math.floor(low) + 1; level < high; ++level) {
        if (!measured.has(level)) remaining.add(level);
      }
    }
    return Math.min(...remaining);
  }

  function nextGeneratorStep(skipSection) {
    const {mode, level, digiSel, fine} = measurement;
    if (mode === 'calibration') generatorStep('linearity');
    else if (mode === 'linearity') {
      if (!skipSection && !fine && level < -40) generatorStep('linearity', level + 5);
      else {
        const next = skipSection ? Infinity : nextFineLevel();
        if (Number.isFinite(next)) generatorStep('linearity', next, false, true);
        else generatorStep('response');
      }
    } else if (mode === 'response') {
      if (!skipSection && !digiSel) generatorStep('response', level, true);
      else generatorStep('image');
    } else go('cleanup');
  }

  function clearPending() {
    clearTimeout(timeout);
    pending = 0;
    pendingKind = '';
    cancelling = false;
    progress.hidden = true;
  }

  function saveJob(error) {
    if (generatorJob) {
      const job = {...generatorJob, runs: [...generatorJob.runs.values()], error};
      generatorJob = null;
      if (job.runs.some(run => run.tone_status || run.skipped)) {
        generatorJobs = generatorJobs.filter(old => old.mode !== job.mode ||
          (job.mode === 'linearity' && old.level !== job.level) ||
          (job.mode === 'response' && old.digiSel !== job.digiSel));
        generatorJobs.push(job);
        generator.render(job.mode);
      }
    } else {
      baselineError = error;
    }
    prepareReport();
  }

  function startCommand(action, kind, payload = {}) {
    const id = ++nextId;
    if (!send({op: 'rx_measurement', action, id, ...payload})) {
      showStatus('Keine Verbindung zur RX-Messung.', true);
      return false;
    }
    pending = id;
    pendingKind = kind;
    renderGuide();
    waitForBackend();
    return true;
  }

  function startProtection(kind) {
    if (startCommand('protect', kind)) {
      setLock(true);
      showStatus('Der IC-7610 prüft TX Inhibit und 0 % RF POWER auf MAIN und SUB …');
    }
  }

  function startMeasure() {
    const job = stage === 'generator-measure' ? {
      ...measurement, level: measurement.mode === 'calibration' ? calibrationLevel.valueAsNumber : measurement.level,
    } : null;
    const payload = job ? {
      experiment: job.mode, generator_dbm: job.level, antenna, digi_sel: job.digiSel,
    } : {};
    if (!startCommand(job ? 'generator' : 'start', 'measure', payload)) return;
    if (job) {
      generatorJob = {...job, runs: new Map()};
    } else {
      resetReport();
      ++revision;
      generatorJobs = [];
      baselineError = '';
      generator.reset();
      generator.render();
      runs.clear();
      selected = selectedFrequency = null;
      plannedFrequencies = [];
      started = new Date();
      renderRuns();
    }
    progress.querySelector('progress').value = 0;
    progress.hidden = false;
    showStatus(job ? 'Generator-Messung startet …' : 'RX-Messreihe startet …');
    cancel.focus();
  }

  function setLock(value) {
    locked = value;
    onProtectionChange();
  }

  function recover(error) {
    if (pendingKind === 'measure') {
      send({op: 'rx_measurement', action: 'cancel', id: pending});
      saveJob(error);
    }
    clearPending();
    go(locked ? 'cleanup' : 'intro');
    showStatus(error, true);
  }

  function disconnect() {
    connected = false;
    if (locked || pending) recover('Die Verbindung wurde während der RX-Messreihe unterbrochen.');
    else renderGuide();
  }

  function waitForBackend() {
    clearTimeout(timeout);
    timeout = setTimeout(() => recover('Keine Antwort auf die RX-Messung.'), 26000);
  }

  function finishEarly() {
    if (!pending) {
      showStatus();
      go('cleanup');
      return;
    }
    if (pendingKind !== 'measure' || cancelling) return;
    if (!send({op: 'rx_measurement', action: 'cancel', id: pending})) {
      disconnect();
      return;
    }
    cancelling = true;
    renderGuide();
    showStatus('RX-Messreihe wird beendet …');
    waitForBackend();
  }

  field('open').addEventListener('click', () => {
    renderRuns();
    generator.render();
    dialog.showModal();
    renderGuide(true);
  });
  frequency.addEventListener('change', () => {
    selectedFrequency = Number(frequency.value);
    renderRuns();
  });
  calibrationLevel.addEventListener('input', () => renderGuide());
  start.addEventListener('click', () => {
    if (pending || start.disabled) return;
    showStatus();
    switch (stage) {
      case 'intro': startProtection('begin'); break;
      case 'load':
      case 'generator-measure': startMeasure(); break;
      case 'generator-offer': startProtection('generator'); break;
      case 'generator-connect': generatorStep('calibration'); break;
      case 'cleanup':
        if (startCommand('release', 'release')) showStatus('Der Sendeschutz wird zurückgesetzt …');
        break;
      case 'complete': go('intro'); break;
    }
  });
  skip.addEventListener('click', () => {
    if (pending || stage !== 'generator-measure' || skip.disabled) return;
    showStatus();
    nextGeneratorStep(true);
  });
  cancel.addEventListener('click', finishEarly);
  close.addEventListener('click', () => {
    if (!locked && !pending) dialog.close();
  });
  dialog.addEventListener('cancel', event => {
    if (!locked && !pending) return;
    event.preventDefault();
    if (stage !== 'cleanup') finishEarly();
  });

  function receiveProtection(message) {
    if (message.id === 0) {
      connected = true;
      setLock(message.locked);
      if (locked && !pending) {
        if (!dialog.open) dialog.showModal();
        go('cleanup');
      } else {
        if (!locked && stage === 'cleanup' && !pending) go('intro');
        renderGuide();
      }
      return;
    }
    if (pending !== message.id || pendingKind === 'measure') return;
    const kind = pendingKind;
    clearPending();
    setLock(message.locked);
    if (message.error) {
      showStatus(message.error, true);
      renderGuide(true);
      return;
    }
    if (kind === 'release') {
      go('complete');
      showStatus('RF POWER bleibt auf 0 % eingestellt.');
    } else if (kind === 'generator') {
      if (antenna !== message.antenna) {
        showStatus('Bitte denselben SUB-Antenneneingang wie bei der 50-Ω-Messung auswählen.', true);
        renderGuide(true);
        return;
      }
      go('generator-connect');
      showStatus('TX Inhibit und 0 % RF POWER auf MAIN und SUB bestätigt.');
    } else {
      antenna = message.antenna;
      go('load');
      showStatus('TX Inhibit und 0 % RF POWER auf MAIN und SUB bestätigt.');
    }
  }

  function receive(message) {
    if (message.phase === 'protection') {
      receiveProtection(message);
      return;
    }
    if (pendingKind !== 'measure' || pending !== message.id) return;
    waitForBackend();
    if (message.phase === 'done') {
      const wasCancelled = cancelling;
      const wasGenerator = Boolean(generatorJob);
      let error = [message.error, message.restore_error].filter(Boolean).map(text => translate(text)).join(' ');
      if (!error && !wasGenerator && ![...runs.values()].some(run => run.result)) {
        error = translate('Der IC-7610 hat keine Messkombination bestätigt.');
      }
      clearPending();
      saveJob(error);
      if (wasCancelled || message.restore_error) go('cleanup');
      else if (error) renderGuide(true);
      else if (wasGenerator) nextGeneratorStep(false);
      else go('generator-offer');
      showStatus(error || (wasGenerator ? 'Generator-Messung abgeschlossen.' : 'RX-Messreihe abgeschlossen.'), Boolean(error));
      return;
    }

    if (message.phase === 'started') {
      if (!generatorJob) plannedFrequencies = message.frequencies_hz;
      return;
    }
    if (message.phase === 'tuning') {
      if (!cancelling) {
        showStatus(translate('SUB wird auf {frequency} abgestimmt …',
          {frequency: number(message.center_hz / 1e6, 6, 'MHz')}));
      }
      return;
    }
    const activeRuns = generatorJob?.runs ?? runs;
    if (message.phase === 'setting') {
      const meter = progress.querySelector('progress');
      meter.max = message.total;
      meter.value = message.step;
      activeRuns.set(message.step, message);
      if (!cancelling) {
        const [preamp, att, ipPlus] = settings(message);
        showStatus(translate('Messung {current}/{total} · {frequency} · P.AMP {preamp} · ATT {att} · IP+ {ipPlus}',
          {current: message.step + 1, total: message.total, frequency: number(message.center_hz / 1e6, 6, 'MHz'),
            preamp, att, ipPlus}));
      }
    } else {
      const run = activeRuns.get(message.step);
      if (!run) return;
      if (message.phase === 'result') {
        if (generatorJob) Object.assign(run, message);
        else run.result = message;
      } else if (message.phase === 'corrected') {
        run.correction = message;
      } else if (message.phase === 'skipped') {
        run.skipped = true;
      }
      progress.querySelector('progress').value = message.step + 1;
    }
    if (!generatorJob) renderRuns();
  }

  return {receive, disconnect, isOpen: () => dialog.open, txLocked: () => locked,
    languageChanged: () => { renderGuide(); renderRuns(); generator.render(); }};
}
