import {locale, setMessage} from '/i18n.js';
import {drawWaterfallRow, waterfallColors} from '/plots.js';
import {SstvImageEditor} from '/sstv-image-editor.js';

const defaultHeight = 256;
export const sstvModes = {
  M1: {name: 'Martin M1', height: defaultHeight},
  M2: {name: 'Martin M2', height: defaultHeight},
  S1: {name: 'Scottie 1', height: defaultHeight},
  S2: {name: 'Scottie 2', height: defaultHeight},
  R36: {name: 'Robot 36', height: 240},
  R72: {name: 'Robot 72', height: 240},
};
const spanHz = 4000;
const chunkRows = 2;
const batchRows = 8;
const responseTimeout = 8000;

export function createSstvPanel({send, step, selectMode, onTxChanged}) {
  const panel = document.getElementById('sstv-panel');
  const node = id => panel.querySelector(`#sstv-${id}`);
  const dialog = document.getElementById('sstv-tx-editor');
  const rxImage = node('image');
  const rxContext = rxImage.getContext('2d');
  const rxLine = rxContext.createImageData(rxImage.width, 1);
  const waterfall = node('waterfall');
  const context = waterfall.getContext('2d');
  const row = context.createImageData(waterfall.width, 1);
  const pixels = new Uint32Array(row.data.buffer);
  const marker = node('sync-marker');
  const mode = node('mode');
  const txMode = node('tx-mode');
  const frequency = node('frequency');
  const status = node('status');
  const rxMode = node('rx-mode');
  const count = node('line-count');
  const afc = node('afc');
  const progress = node('progress');
  const scanline = node('tx-scanline');
  const level = node('tx-level');
  const levelValue = node('tx-level-value');
  const txStatus = node('tx-status');
  const toggle = node('tx-toggle');
  const stepButtons = panel.querySelectorAll('[data-sstv-step]');
  const editor = new SstvImageEditor(panel, dialog, renderTx);

  let radio = {};
  let frame = null;
  let palette = waterfallColors('blue', -120, -25);
  let wheel = 0;
  let nextId = 0;
  let job = null;
  let timer = 0;

  function clearWaterfall() {
    context.clearRect(0, 0, waterfall.width, waterfall.height);
    wheel = 0;
  }

  function renderRx() {
    rxMode.textContent = sstvModes[frame?.mode]?.name || '';
    const label = frame?.complete === true ? 'Bild vollständig' :
      frame?.complete === false ? 'Teilbild' :
      frame?.locked ? 'SSTV synchronisiert' : radio.receiving ? 'Suche SSTV-Sync' : 'Warte auf MAIN-Audio';
    if (status.dataset.label !== label) {
      status.dataset.label = label;
      setMessage(status, label);
    }
    status.classList.toggle('locked', frame?.complete === true || frame?.locked === true);
    count.textContent = frame?.lines ? `${frame.lines}${frame.partial ? '' : ` / ${rxImage.height}`}` : '';
    const offset = frame?.offset;
    afc.textContent = Number.isFinite(offset) ? `AFC ${offset > 0 ? '+' : ''}${offset} Hz` : '';
    const sync = 1200 + offset;
    marker.hidden = !frame?.locked || !(sync >= 0 && sync <= spanHz);
    if (!marker.hidden) marker.style.left = `${100 * sync / spanHz}%`;
  }

  function receive(message) {
    if (!radio.enabled) return;
    if (message.type === 'sstv-begin' && Object.hasOwn(sstvModes, message.mode)) {
      frame = {mode: message.mode, partial: message.partial, lines: 0};
      rxImage.height = sstvModes[message.mode].height;
    } else if (message.type === 'sstv-line' && frame && frame.complete === undefined) {
      const index = message.row;
      if (!Number.isInteger(index) || index < 0 || index >= rxImage.height ||
          typeof message.rgb !== 'string' || message.rgb.length !== rxImage.width * 4) return;
      let rgb;
      try { rgb = atob(message.rgb); } catch { return; }
      if (rgb.length !== rxImage.width * 3) return;
      for (let x = 0; x < rxImage.width; ++x) {
        rxLine.data[4 * x] = rgb.charCodeAt(3 * x);
        rxLine.data[4 * x + 1] = rgb.charCodeAt(3 * x + 1);
        rxLine.data[4 * x + 2] = rgb.charCodeAt(3 * x + 2);
        rxLine.data[4 * x + 3] = 255;
      }
      rxContext.putImageData(rxLine, 0, index);
      ++frame.lines;
      frame.locked = message.locked === true;
      frame.offset = message.offset_hz;
    } else if (message.type === 'sstv-end' && frame) {
      frame.complete = message.complete === true && !frame.partial;
      frame.locked = false;
      frame.offset = undefined;
    }
    renderRx();
  }

  function addFrame(levels, halfSpan) {
    if (!radio.enabled || !radio.receiving || !radio.sideband || levels.length < 3 || !(halfSpan > 0)) return;
    const center = Math.floor(levels.length / 2);
    const binsPerHz = (radio.sideband === 'LSB' ? -1 : 1) * center / halfSpan;
    drawWaterfallRow(waterfall, context, row, pixels, palette, levels, center, spanHz * binsPerHz);
  }

  function renderTx() {
    const busy = job !== null;
    toggle.disabled = job?.phase === 'stopping' ||
      (!busy && (!radio.canSend || editor.image.hidden || editor.loading));
    toggle.dataset.active = String(busy);
    setMessage(toggle, busy ? 'Stopp' : 'Start');
    mode.disabled = !radio.enabled || busy || radio.controlsLocked;
    editor.setBusy(busy);
    level.disabled = txMode.disabled = busy;
    progress.hidden = job?.phase !== 'uploading';
    progress.max = job?.height ?? editor.image.height;
    progress.value = job?.nextRow ?? 0;
    if (job?.phase !== 'sending') scanline.hidden = true;
  }

  function setTxStatus(text, error = false) {
    setMessage(txStatus, text);
    txStatus.classList.toggle('error', error);
  }

  function finish(text, error = false) {
    clearTimeout(timer);
    job = null;
    setTxStatus(text, error);
    renderTx();
    onTxChanged();
  }

  function expectReply() {
    clearTimeout(timer);
    timer = setTimeout(() => {
      if (!job) return;
      send({op: 'sstv_tx_stop', id: job.id});
      finish('Keine Antwort von SSTV-TX.', true);
    }, responseTimeout);
  }

  function start() {
    const canvas = editor.image;
    const rgba = editor.context.getImageData(0, 0, canvas.width, canvas.height).data;
    const rgb = new Uint8Array(canvas.width * canvas.height * 3);
    for (let src = 0, dst = 0; src < rgba.length; src += 4, dst += 3) {
      rgb[dst] = rgba[src];
      rgb[dst + 1] = rgba[src + 1];
      rgb[dst + 2] = rgba[src + 2];
    }
    nextId = (nextId % 0xffffffff) + 1;
    if (!send({op: 'sstv_tx_prepare', id: nextId, mode: txMode.value, dial_hz: radio.dial, level: Number(level.value)})) return;
    job = {id: nextId, rgb, phase: 'uploading', nextRow: 0, height: canvas.height};
    setTxStatus('SSTV-Bild wird übertragen …');
    expectReply();
    renderTx();
    onTxChanged();
  }

  function receiveTx(message) {
    if (!job || message.id !== job.id) return;
    if (message.type === 'sstv-tx-progress') {
      const row = message.row;
      if (job.phase === 'sending' && Number.isInteger(row) && row >= 0 && row < job.height) {
        scanline.style.top = `${100 * (row + .5) / job.height}%`;
        scanline.hidden = false;
      }
      return;
    }
    if (message.type === 'sstv-tx-upload') {
      if (job.phase !== 'uploading' || message.next_row !== job.nextRow) return;
      if (job.nextRow === job.height) {
        if (!send({op: 'sstv_tx_start', id: job.id})) {
          finish('SSTV-Bildübertragung unterbrochen.', true);
          return;
        }
        job.phase = 'starting';
        job.rgb = null;
        setTxStatus('SSTV startet …');
      } else {
        const bytesPerRow = editor.image.width * 3;
        const end = job.nextRow + batchRows;
        for (let index = job.nextRow; index < end; index += chunkRows) {
          const data = job.rgb.subarray(index * bytesPerRow, (index + chunkRows) * bytesPerRow);
          const rgb = btoa(String.fromCharCode(...data));
          if (!send({op: 'sstv_tx_chunk', id: job.id, row: index, rgb})) {
            finish('SSTV-Bildübertragung unterbrochen.', true);
            return;
          }
        }
        job.nextRow = end;
      }
      expectReply();
      renderTx();
      return;
    }
    if (!message.sending) {
      const stopped = job.phase === 'stopping' || message.text === 'SSTV-Sendung gestoppt.';
      finish(message.text || (stopped ? 'SSTV-Sendung gestoppt.' : 'SSTV-Bild gesendet.'), !!message.text && !stopped);
    } else if (job.phase !== 'stopping') {
      clearTimeout(timer);
      job.phase = 'sending';
      setTxStatus('SSTV sendet …');
      renderTx();
    }
  }

  function stop() {
    if (!job || job.phase === 'stopping') return;
    const sent = send({op: 'sstv_tx_stop', id: job.id});
    if (job.phase === 'uploading' || !sent) {
      finish('SSTV-Sendung gestoppt.');
      return;
    }
    job.phase = 'stopping';
    setTxStatus('SSTV beendet die Sendung …');
    expectReply();
    renderTx();
  }

  function update(next) {
    if (next.band !== radio.band || next.sideband !== radio.sideband ||
        next.dial !== radio.dial || next.receiving !== radio.receiving) clearWaterfall();
    radio = next;
    panel.hidden = !next.enabled;
    if (next.enabled) mode.value = next.mode;
    for (const button of stepButtons) button.disabled = !next.tuning;
    frequency.textContent = next.dial
      ? `MAIN ${(next.dial / 1e6).toLocaleString(locale, {minimumFractionDigits: 6})} MHz${next.sideband ? ` · ${next.sideband}` : ''}`
      : 'MAIN';
    renderRx();
    renderTx();
  }

  mode.addEventListener('change', () => selectMode(mode.value));
  txMode.addEventListener('change', () => {
    editor.setHeight(sstvModes[txMode.value].height);
    renderTx();
  });
  toggle.addEventListener('click', () => job ? stop() : start());
  level.addEventListener('input', () => { levelValue.value = `${level.value} %`; });
  for (const button of stepButtons) button.addEventListener('click', () => step(Number(button.dataset.sstvStep)));
  waterfall.addEventListener('wheel', event => {
    if (!radio.tuning || !event.deltaY) return;
    event.preventDefault();
    wheel -= event.deltaY / (event.deltaMode === 1 ? 3 : event.deltaMode === 2 ? 1 : 100);
    const steps = Math.trunc(wheel);
    wheel -= steps;
    if (steps) step(steps);
  }, {passive: false});
  waterfall.addEventListener('keydown', event => {
    if (!radio.tuning) return;
    const direction = {ArrowLeft: -1, ArrowDown: -1, ArrowRight: 1, ArrowUp: 1}[event.key];
    if (!direction) return;
    event.preventDefault();
    step(direction);
  });

  return {
    addFrame, clearWaterfall, receive, receiveTx, stop, update,
    busy: () => job !== null,
    keepAlive() {
      if (job?.phase === 'starting' || job?.phase === 'sending') {
        send({op: 'sstv_tx_keepalive', id: job.id});
      }
    },
    disconnect() {
      if (dialog.open) dialog.close();
      frame = null;
      rxContext.clearRect(0, 0, rxImage.width, rxImage.height);
      clearWaterfall();
      finish('');
    },
    setStyle(lower, upper, color) { palette = waterfallColors(color, lower, upper); },
  };
}
