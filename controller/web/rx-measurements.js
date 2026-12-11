import {locale, setMessage, translate} from '/i18n.js';

export function number(value, digits = 1, unit = '') {
  return Number.isFinite(value)
    ? new Intl.NumberFormat(locale, {maximumFractionDigits: digits}).format(value) + (unit ? ' ' + unit : '')
    : '–';
}

export function span(low, high) {
  return `${number(low / 1e6, 6)}–${number(high / 1e6, 6)} MHz`;
}

export function preampName(level) {
  return translate(['Aus', 'Stufe 1', 'Stufe 2'][level]);
}

export function idealGain(delta) {
  if (!(delta > 0) || !Number.isFinite(delta)) return null;
  return -10 * Math.log(-Math.expm1(-delta * Math.LN10 / 10)) / Math.LN10;
}

export function interpretation(delta) {
  if (!Number.isFinite(delta)) return 'Kein auswertbares Messpaar.';
  if (delta < 0) return 'Der Antennenpegel liegt unter der Referenz. Bitte Anschlüsse und Messbedingungen prüfen.';
  if (delta < 3) return 'Das Empfängerrauschen spielt eine große Rolle.';
  if (delta < 6) return 'Das Empfängerrauschen ist noch relevant.';
  if (delta < 10) return 'Die Anlage ist bereits recht empfindlich.';
  if (delta < 15) return 'Ein empfindlicherer Empfänger bringt kaum noch etwas.';
  if (delta < 20) return 'Die Antenne bestimmt fast den gesamten Rauschpegel.';
  return 'Das Empfängerrauschen ist praktisch bedeutungslos.';
}

function deltaFor(ref, ant, refNoise, antNoise) {
  return ref?.phase === 'result' && ant?.phase === 'result' && !ref.clip_count && !ant.clip_count &&
    Number.isFinite(refNoise) && Number.isFinite(antNoise) ? antNoise - refNoise : null;
}

export function pairStatus(pair) {
  if (pair.ref?.clip_count || pair.ant?.clip_count) return 'I/Q-Pegel am Anschlag';
  if (pair.ref?.phase === 'skipped' || pair.ant?.phase === 'skipped') return 'Stufe vom IC-7610 nicht bestätigt';
  if (!pair.ref || !pair.ant) return 'Messpaar unvollständig';
  if (!pair.matched) return 'Messfenster oder Einstellungen weichen ab';
  if (pair.delta === null) return 'Rauschwert fehlt';
  return '';
}

function recommend(pairs) {
  // A candidate must cover every measured slice of this band or frequency window.
  const slices = new Set(pairs.map(pair => pair.low));
  const candidates = [0, 1, 2].flatMap(level => {
    const values = pairs.filter(pair => pair.preamp === level && Number.isFinite(pair.delta));
    if (values.length !== slices.size) return [];
    return [{level, delta: Math.min(...values.map(pair => pair.delta))}];
  });
  const adequate = candidates.find(candidate => candidate.delta >= 10);
  if (adequate) return adequate;
  const best = candidates.reduce((choice, candidate) => !choice || candidate.delta > choice.delta ? candidate : choice, null);
  return best;
}

export function recommendationText(recommendation) {
  if (!recommendation) return translate('Keine Empfehlung');
  const level = preampName(recommendation.level);
  return recommendation.delta >= 10 ? level : translate('{level} (beste gemessene Stufe)', {level});
}

export function analyzeScan(scan) {
  const steps = [...new Set([...scan.reference.keys(), ...scan.antenna.keys()])].sort((a, b) => a - b);
  const pairs = steps.map(step => {
    const ref = scan.reference.get(step);
    const ant = scan.antenna.get(step);
    const point = ref ?? ant;
    const matched = !ref || !ant || ['low_hz', 'high_hz', 'center_hz', 'preamp', 'bin_hz'].every(key =>
      ref.phase === 'skipped' || ant.phase === 'skipped' || ref[key] === ant[key]);
    return {step, low: point.low_hz, high: point.high_hz, center: point.center_hz, preamp: point.preamp,
      ref, ant, matched, delta: matched ? deltaFor(ref, ant, ref?.noise_density_dbfs_hz, ant?.noise_density_dbfs_hz) : null};
  });

  const scopes = new Map();
  for (const pair of pairs) {
    const windowKey = `window/${pair.low}`;
    if (!scopes.has(windowKey)) scopes.set(windowKey, {low: pair.low, high: pair.high, pairs: []});
    scopes.get(windowKey).pairs.push(pair);
    for (const section of pair.ref?.bands ?? pair.ant?.bands ?? []) {
      const opposite = pair.ant?.bands?.find(item => item.band === section.band && item.low_hz === section.low_hz);
      if (!scopes.has(section.band)) {
        scopes.set(section.band, {band: section.band, low: section.low_hz, high: section.high_hz, pairs: []});
      }
      const scope = scopes.get(section.band);
      scope.high = Math.max(scope.high, section.high_hz);
      scope.pairs.push({low: section.low_hz, preamp: pair.preamp,
        delta: pair.matched ? deltaFor(pair.ref, pair.ant, section.noise_density_dbfs_hz, opposite?.noise_density_dbfs_hz) : null});
    }
  }
  const bands = [...scopes.values()].filter(scope => scope.band);
  const summaries = [...scopes.values()]
    .filter(scope => scope.band || !bands.some(band => band.low === scope.low && band.high === scope.high))
    .sort((a, b) => Number(Boolean(b.band)) - Number(Boolean(a.band)) || a.low - b.low)
    .map(scope => {
      const best = scan.referenceComplete && scan.antennaComplete ? recommend(scope.pairs) : null;
      return {...scope, recommendation: best?.delta > 0 ? best : null, delta: best?.delta};
    });
  return {pairs, summaries};
}

export function combNotes(comb) {
  const notes = [];
  if (Number.isFinite(comb.separation)) {
    notes.push(translate('Doppellinien im Abstand von {offset}', {offset: number(comb.separation, 0, 'Hz')}));
  }
  if (comb.sections?.length > 1) {
    notes.push(translate('{count} beobachtete Teilbereiche', {count: number(comb.sections.length, 0)}));
  }
  if (comb.clock) notes.push(translate('Abstand passt zum RX-Takt'));
  return notes.join(' · ') || '–';
}

export function combSummary(combs) {
  if (!combs) return translate('Die Störkammerkennung ist für diesen Bericht nicht verfügbar.');
  return translate('{lines} verschiedene Linien erkannt (50 Ω {ref}, Antenne {ant}). Davon {unmatched} ohne belastbare Kammzuordnung.', {
    lines: number(combs.lines, 0), ref: number(combs.reference, 0), ant: number(combs.antenna, 0),
    unmatched: number(combs.unmatched, 0),
  });
}

function compareSpurs(pair) {
  const ascending = (a, b) => a.frequency_hz - b.frequency_hz;
  const reference = [...(pair.ref?.spurs ?? [])].sort(ascending);
  const antenna = [...(pair.ant?.spurs ?? [])].sort(ascending);
  const comparable = pair.matched && pair.ref?.phase === 'result' && pair.ant?.phase === 'result' &&
    !pair.ref.clip_count && !pair.ant.clip_count;
  const antennaOnly = comparable ? 'Nur in der Antennenliste' : 'An der Antenne';
  const rows = [];
  let index = 0;
  function antennaRow(ant) {
    rows.push({ant, frequency: ant.frequency_hz, label: antennaOnly});
  }
  for (const ref of reference) {
    let ant;
    if (comparable) {
      const tolerance = 0.6 * pair.ref.bin_hz;
      while (index < antenna.length && antenna[index].frequency_hz < ref.frequency_hz - tolerance) {
        antennaRow(antenna[index++]);
      }
      while (index + 1 < antenna.length && antenna[index].frequency_hz <= ref.frequency_hz + tolerance &&
             Math.abs(antenna[index + 1].frequency_hz - ref.frequency_hz) < Math.abs(antenna[index].frequency_hz - ref.frequency_hz)) {
        antennaRow(antenna[index++]);
      }
      if (index < antenna.length && Math.abs(antenna[index].frequency_hz - ref.frequency_hz) <= tolerance) {
        ant = antenna[index++];
      }
    }
    rows.push({ref, ant, frequency: ref.frequency_hz, label: ant ? 'In beiden Aufnahmen' : 'Am 50-Ω-Abschluss'});
  }
  while (index < antenna.length) antennaRow(antenna[index++]);
  return rows.sort((a, b) => a.frequency - b.frequency);
}

function portName(port) {
  return port % 2 ? 'RX ANT IN' : `ANT ${Math.floor(port / 2) + 1}`;
}

export function createRxMeasurements(send, onProtectionChange, activeBand) {
  const field = name => document.getElementById('rx-measurements' + (name ? '-' + name : ''));
  const dialog = field();
  const low = field('low');
  const high = field('high');
  const start = field('start');
  const cancel = field('cancel');
  const close = field('close');
  const open = field('open');
  const status = field('status');
  const progress = field('progress');
  const meter = progress.querySelector('progress');
  const pointSelect = field('point');
  const download = field('download');
  let scan;
  let points = [];
  let reportUrl;
  let combWorker;
  let revision = 0;
  let nextId = 0;
  let pending;
  let timeout;
  let connected = false;
  let radioInRx = false;
  let locked = false;
  let port = -1;
  let stage = 'intro';

  function showMessage(node, text = '', error = false) {
    setMessage(node, text);
    node.hidden = !text;
    node.classList.toggle('setting-error', error);
  }

  function go(next) {
    stage = next;
    renderGuide(true);
  }

  function renderGuide(focus = false) {
    const guide = {
      intro: ['Frequenzbereich wählen',
        'Der IC-7610 misst zuerst am 50-Ω-Abschluss und danach an der Antenne. Bleibe bis zum Ende auf Empfang.',
        'Sendeschutz prüfen',
        'Die Schrittweite ergibt sich aus der nutzbaren I/Q-Bandbreite. Pro Messfenster werden die verfügbaren P.AMP-Stufen verglichen.'],
      reference: ['50-Ω-Abschluss anschließen',
        translate('Prüfe die Anzeige INH am IC-7610. Schließe dann den 50-Ω-Abschluss an {port} an.', {port: portName(port)}),
        'Abschluss angeschlossen · Referenz messen',
        'Lass Antennenauswahl und Empfangseinstellungen am Funkgerät während der Messreihe unverändert.'],
      antenna: ['Antenne anschließen',
        translate('Prüfe die Anzeige INH. Ersetze den 50-Ω-Abschluss an {port} durch die Stationsantenne.', {port: portName(port)}),
        'Antenne angeschlossen · Antenne messen',
        'Halte die Umgebung während beider Durchläufe möglichst unverändert.'],
      cleanup: ['Normalen Antennenanschluss prüfen',
        'Entferne gegebenenfalls den 50-Ω-Abschluss und stelle den normalen Antennenanschluss wieder her.',
        'Antenne angeschlossen · Sendeschutz zurücksetzen',
        'Der Assistent setzt TX Inhibit nach deiner Bestätigung auf den vorherigen Zustand zurück. RF POWER bleibt bei 0 %.'],
      complete: ['RX-Messassistent beendet', 'Der Sendeschutz wurde zurückgesetzt.', 'Neue RX-Messreihe vorbereiten'],
    };
    const [title, prompt, action, detail] = guide[stage];
    const heading = field('stage');
    setMessage(heading, title);
    setMessage(field('prompt'), prompt);
    const waitingForRx = stage === 'cleanup' && !radioInRx;
    showMessage(field('description'), waitingForRx
      ? 'Warte auf bestätigten Empfang. Der Dialog kann geschlossen und später zum Zurücksetzen erneut geöffnet werden.'
      : detail);
    field('range').hidden = stage !== 'intro';
    low.disabled = high.disabled = stage !== 'intro' || Boolean(pending);
    setMessage(start, action);
    start.hidden = Boolean(pending);
    start.disabled = !connected || waitingForRx;
    setMessage(cancel, pending?.source ? 'Messung abbrechen' : 'Messreihe beenden');
    cancel.hidden = pending ? !pending.source : !locked || stage === 'cleanup';
    cancel.disabled = Boolean(pending?.cancelling);
    setMessage(close, locked ? 'Schließen · Sendeschutz bleibt aktiv' : 'Schließen');
    close.hidden = Boolean(pending);
    if (focus && dialog.open) {
      heading.focus();
      dialog.scrollTop = 0;
    }
  }

  function appendRows(element, rows) {
    element.replaceChildren(...rows.map(values => {
      const row = document.createElement('tr');
      for (const value of values) row.insertCell().textContent = value;
      return row;
    }));
  }

  function renderPoint() {
    const pair = points.find(item => item.step === Number(pointSelect.value));
    if (!pair || !field('details').open) return;
    field('noise').textContent = translate('50 Ω {ref} · Antenne {ant} · Zunahme {delta} · {assessment}', {
      ref: number(pair.ref?.noise_density_dbfs_hz, 1, 'dBFS/Hz'), ant: number(pair.ant?.noise_density_dbfs_hz, 1, 'dBFS/Hz'),
      delta: number(pair.delta, 1, 'dB'), assessment: translate(pairStatus(pair) || interpretation(pair.delta)),
    });
    const spurs = compareSpurs(pair);
    field('spur-note').textContent = translate('Linien ab 12 dB über dem lokalen Rauschboden. 50 Ω: {ref} · Antenne: {ant} · nur in der Antennenliste: {extra}.', {
      ref: pair.ref?.spurs?.length ?? '–',
      ant: pair.ant?.spurs?.length ?? '–',
      extra: pair.matched && pair.ref?.spurs && pair.ant?.spurs && !pair.ref.clip_count && !pair.ant.clip_count
        ? spurs.filter(line => !line.ref).length : '–',
    });
    appendRows(field('spurs'), spurs.map(line => [
      number(line.frequency, 0, 'Hz'), number(line.ref?.dbfs), number(line.ant?.dbfs), translate(line.label),
    ]));
    field('spur-table').hidden = !spurs.length;
  }

  function renderResults() {
    const {pairs, summaries} = scan ? analyzeScan(scan) : {pairs: [], summaries: []};
    points = pairs;
    field('results').hidden = !pairs.length;
    const selected = pointSelect.value;
    pointSelect.replaceChildren(...pairs.map(pair => new Option(
      `${span(pair.low, pair.high)} · P.AMP ${preampName(pair.preamp)}`, pair.step)));
    if (pairs.some(pair => String(pair.step) === selected)) pointSelect.value = selected;
    appendRows(field('summary'), summaries.map(({band, low, high, recommendation, delta}) => [
      [band, span(low, high)].filter(Boolean).join(' · '), recommendationText(recommendation),
      number(delta, 1, 'dB'), number(idealGain(delta), 3, 'dB'), translate(interpretation(delta)),
    ]));
    const patterns = scan?.combs?.patterns ?? [];
    field('comb-table').hidden = !patterns.length;
    field('comb-status').textContent = combWorker
      ? translate('Störkämme werden gesucht …')
      : [scan?.combs && !patterns.length ? translate('Kein belastbarer Störkamm gefunden.') : '',
        combSummary(scan?.combs)].filter(Boolean).join(' ');
    appendRows(field('combs'), patterns.map(comb => [
      number(comb.spacing, 0, 'Hz'), span(comb.low, comb.high),
      `${number(comb.ref, 0)} / ${number(comb.ant, 0)}`, combNotes(comb),
    ]));
    renderPoint();
  }

  function analyzeCombs() {
    combWorker?.terminate();
    combWorker = undefined;
    delete scan.combs;
    let binHz = 0;
    function frequencies(captures) {
      const lines = [];
      for (const capture of captures.values()) {
        if (capture.phase !== 'result' || capture.clip_count) continue;
        binHz = Math.max(binHz, capture.bin_hz || 0);
        for (const line of capture.spurs ?? []) lines.push(line.frequency_hz);
      }
      return lines;
    }
    const reference = frequencies(scan.reference);
    const antenna = frequencies(scan.antenna);
    if (!reference.length && !antenna.length) {
      scan.combs = {patterns: [], lines: 0, reference: 0, antenna: 0, unmatched: 0};
      renderResults();
      prepareReport();
      return;
    }
    function finish(combs) {
      combWorker?.terminate();
      combWorker = undefined;
      scan.combs = combs;
      renderResults();
      prepareReport();
    }
    try {
      const worker = new Worker('/rx-combs.js', {type: 'module'});
      combWorker = worker;
      worker.onmessage = event => {
        if (combWorker === worker) finish(event.data);
      };
      worker.onerror = () => {
        if (combWorker === worker) finish(undefined);
      };
      worker.postMessage({reference, antenna, binHz: binHz || undefined});
    } catch (error) {
      console.error(error);
      finish(undefined);
    }
    renderResults();
  }

  function prepareReport() {
    const job = ++revision;
    if (reportUrl) URL.revokeObjectURL(reportUrl);
    reportUrl = undefined;
    download.hidden = true;
    download.removeAttribute('href');
    const reportStatus = field('report-status');
    showMessage(reportStatus);
    if (combWorker || !scan || !(scan.reference.size || scan.antenna.size)) return;
    const snapshot = {...scan, reference: new Map(scan.reference), antenna: new Map(scan.antenna), errors: [...scan.errors]};
    showMessage(reportStatus, 'PDF-Bericht wird erstellt …');
    import('/rx-report.js').then(({buildRxReport}) => buildRxReport(snapshot)).then(blob => {
      if (job !== revision) return;
      reportUrl = URL.createObjectURL(blob);
      download.href = reportUrl;
      download.download = `kmcontrol-station-${snapshot.started.toISOString().slice(0, 19).replaceAll(':', '-')}.pdf`;
      download.hidden = false;
      showMessage(reportStatus);
    }).catch(problem => {
      console.error(problem);
      if (job === revision) showMessage(reportStatus, 'PDF-Bericht konnte nicht erstellt werden.', true);
    });
  }

  function setLock(value) {
    locked = value;
    setMessage(open, locked ? 'RX Messungen · Sendeschutz aktiv' : 'RX Messungen');
    onProtectionChange();
  }

  function receiveRadioStatus(phase) {
    radioInRx = phase === 'rx';
    if (stage === 'cleanup') renderGuide();
  }

  function clearPending() {
    clearTimeout(timeout);
    pending = undefined;
    progress.hidden = true;
  }

  function abortPending(error) {
    if (pending?.source) {
      send({op: 'rx_measurement', action: 'cancel', id: pending.id});
      scan.errors.push(error);
      analyzeCombs();
    }
    clearPending();
    go(locked ? 'cleanup' : 'intro');
    showMessage(status, error, true);
  }

  function waitForBackend() {
    clearTimeout(timeout);
    timeout = setTimeout(() => abortPending('Keine Antwort auf die RX-Messung.'), 26000);
  }

  function command(action, payload = {}, source) {
    const id = ++nextId;
    if (!send({op: 'rx_measurement', action, id, ...payload})) {
      showMessage(status, 'Keine Verbindung zur RX-Messung.', true);
      return false;
    }
    pending = {id, action, source};
    renderGuide();
    waitForBackend();
    return true;
  }

  function finishEarly() {
    if (!pending) {
      showMessage(status);
      go('cleanup');
    } else if (pending.source && !pending.cancelling) {
      if (!send({op: 'rx_measurement', action: 'cancel', id: pending.id})) {
        disconnect();
        return;
      }
      pending.cancelling = true;
      showMessage(status, 'RX-Messreihe wird beendet …');
      renderGuide();
      waitForBackend();
    }
  }

  function disconnect() {
    connected = false;
    radioInRx = false;
    if (locked || pending) abortPending('Die Verbindung wurde während der RX-Messreihe unterbrochen.');
    else renderGuide();
  }

  function resetFrequencies() {
    const band = activeBand();
    low.value = (band?.low_hz ?? 28e6) / 1e6;
    high.value = (band?.high_hz ?? 29e6) / 1e6;
    high.setCustomValidity('');
  }

  open.addEventListener('click', () => {
    if (!low.value) resetFrequencies();
    dialog.showModal();
    renderGuide(true);
  });
  pointSelect.addEventListener('change', renderPoint);
  field('details').addEventListener('toggle', renderPoint);
  field('range').addEventListener('input', () => high.setCustomValidity(''));
  start.form.addEventListener('submit', event => {
    event.preventDefault();
    if (pending || start.disabled) return;
    showMessage(status);
    if (stage === 'intro') {
      const lowHz = Math.round(low.valueAsNumber * 1e6);
      const highHz = Math.round(high.valueAsNumber * 1e6);
      if (lowHz >= highHz) {
        high.setCustomValidity(translate('Die Stoppfrequenz muss über der Startfrequenz liegen.'));
        high.reportValidity();
        return;
      }
      if (!command('protect')) return;
      combWorker?.terminate();
      combWorker = undefined;
      scan = {lowHz, highHz, started: new Date(), reference: new Map(), antenna: new Map(), errors: []};
      prepareReport();
      renderResults();
      setLock(true);
      showMessage(status, 'Der IC-7610 prüft TX Inhibit und 0 % RF POWER auf MAIN und SUB …');
    } else if (stage === 'reference' || stage === 'antenna') {
      if (!command(stage, {start_hz: scan.lowHz, stop_hz: scan.highHz}, stage)) return;
      combWorker?.terminate();
      combWorker = undefined;
      delete scan.combs;
      scan[stage].clear();
      scan.errors = [];
      scan[stage + 'Started'] = new Date();
      meter.max = 1;
      meter.value = 0;
      progress.hidden = false;
      showMessage(status, 'RX-Messreihe startet …');
      cancel.focus();
    } else if (stage === 'cleanup') {
      if (command('release')) showMessage(status, 'Der Sendeschutz wird zurückgesetzt …');
    } else {
      resetFrequencies();
      go('intro');
    }
  });
  cancel.addEventListener('click', finishEarly);
  close.addEventListener('click', () => {
    if (!pending) dialog.close();
  });
  dialog.addEventListener('cancel', event => {
    if (!pending) return;
    event.preventDefault();
    if (pending.source) finishEarly();
  });

  function receiveProtection(message) {
    if (message.id === 0) {
      connected = true;
      setLock(message.locked);
      if (locked && !pending) {
        go('cleanup');
      } else {
        if (!locked && stage === 'cleanup') go('intro');
        renderGuide();
      }
      return;
    }
    if (pending?.id !== message.id || pending.source) return;
    const action = pending.action;
    clearPending();
    setLock(message.locked);
    if (message.error) {
      go(locked ? 'cleanup' : 'intro');
      showMessage(status, message.error, true);
    } else if (action === 'release') {
      go('complete');
      showMessage(status, 'RF POWER bleibt auf 0 % eingestellt.');
    } else {
      port = message.antenna;
      scan.port = portName(port);
      go('reference');
      showMessage(status, 'TX Inhibit und 0 % RF POWER auf MAIN und SUB bestätigt.');
    }
  }

  function receive(message) {
    if (message.phase === 'protection') {
      receiveProtection(message);
      return;
    }
    if (!pending?.source || pending.id !== message.id) return;
    const source = pending.source;
    waitForBackend();
    if (message.phase === 'started') {
      Object.assign(scan, {stepHz: message.step_hz, seconds: message.seconds, sampleRate: message.sample_rate});
      meter.max = message.total;
    } else if (message.phase === 'setting' && !pending.cancelling) {
      showMessage(status, translate('Messung {current}/{total} · {range} · P.AMP {preamp}', {
        current: message.step + 1, total: message.total, range: span(message.low_hz, message.high_hz),
        preamp: preampName(message.preamp),
      }));
    } else if (message.phase === 'recovering' && !pending.cancelling) {
      showMessage(status, 'CI-V-Verbindung unterbrochen. Der Messpunkt wird nach bestätigtem Empfang wiederholt …');
    } else if (message.phase === 'restoring') {
      showMessage(status, 'SUB-Einstellungen werden wiederhergestellt …');
    } else if (message.phase === 'spurs') {
      const chunk = pending.spurs ??= {step: message.step, lines: []};
      if (chunk.step !== message.step || chunk.lines.length !== message.first) {
        abortPending('Die Störlinien wurden unvollständig übertragen.');
        return;
      }
      chunk.lines.push(...message.lines);
    } else if (message.phase === 'result' || message.phase === 'skipped') {
      if (message.phase === 'result' && Number.isInteger(message.spur_count)) {
        const chunk = pending.spurs ?? {step: message.step, lines: []};
        if (chunk.step !== message.step || chunk.lines.length !== message.spur_count) {
          abortPending('Die Störlinien wurden unvollständig übertragen.');
          return;
        }
        message.spurs = chunk.lines;
      }
      delete pending.spurs;
      scan[source].set(message.step, message);
      meter.value = message.step + 1;
    } else if (message.phase === 'done') {
      const cancelled = pending.cancelling;
      clearPending();
      scan.errors = [message.error, message.radio_cause, message.restore_error].filter(Boolean);
      if (!scan.errors.length && ![...scan[source].values()].some(point => point.phase === 'result')) {
        scan.errors.push('Der IC-7610 hat keine Messkombination bestätigt.');
      }
      scan[source + 'Complete'] = !scan.errors.length;
      scan.finished = new Date();
      analyzeCombs();
      if (cancelled || message.restore_error) go('cleanup');
      else if (scan.errors.length) renderGuide(true);
      else go(source === 'reference' ? 'antenna' : 'cleanup');
      showMessage(status, scan.errors.length ? scan.errors.map(error => translate(error)).join(' ')
        : source === 'reference' ? '50-Ω-Messreihe abgeschlossen' : 'RX-Messreihe abgeschlossen.', Boolean(scan.errors.length));
    }
  }

  return {receive, receiveRadioStatus, disconnect, isOpen: () => dialog.open, txLocked: () => locked,
    languageChanged() {
      renderGuide();
      renderResults();
      if (!pending) prepareReport();
    }};
}
