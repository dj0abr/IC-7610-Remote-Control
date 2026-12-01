import {locale, setMessage, translate} from '/i18n.js';
import {drawWaterfallRow, minimumLevel, waterfallColors} from '/plots.js';

const historyLimit = 16384;
const spanHz = 1600;

export function createRttyPanel({step, setReverse, send, preferences, savePreferences, onTxChanged}) {
  const panel = document.getElementById('rtty-panel');
  const frequency = panel.querySelector('#rtty-frequency');
  const reverse = panel.querySelector('#rtty-reverse');
  const output = panel.querySelector('#rtty-text');
  const canvas = panel.querySelector('#rtty-waterfall');
  const controls = panel.querySelectorAll('[data-rtty-step]');
  const tx = createRttyTx(panel, output, {send, preferences, savePreferences, onTxChanged});
  const markers = panel.querySelectorAll('.rtty-tone');
  const context = canvas.getContext('2d');
  const row = context.createImageData(canvas.width, 1);
  const pixels = new Uint32Array(row.data.buffer);
  let style = {lower: -120, upper: -25, color: 'blue'};
  let palette, paletteLower, paletteUpper, noiseFloor;
  let radio = {};
  let afterCr = false;
  let wheel = 0;
  let leftHz = 0;

  function clearWaterfall() {
    context.clearRect(0, 0, canvas.width, canvas.height);
    noiseFloor = undefined;
    wheel = 0;
  }

  function clearText() {
    output.value = '';
    afterCr = false;
  }

  function update(next) {
    const {enabled, band, dial, sideband, tuning} = next;
    if (enabled !== radio.enabled || band !== radio.band || sideband !== radio.sideband || !dial || !radio.dial) {
      clearWaterfall();
    } else if (dial !== radio.dial) {
      const direction = sideband === 'LSB' ? -1 : 1;
      const shift = Math.round(direction * (radio.dial - dial) * canvas.width / spanHz);
      if (Math.abs(shift) >= canvas.width) {
        clearWaterfall();
      } else if (shift) {
        context.drawImage(canvas, shift, 0);
        context.clearRect(shift > 0 ? 0 : canvas.width + shift, 0, Math.abs(shift), canvas.height);
      }
    }
    if (enabled && (!radio.enabled || next.reverse !== radio.reverse)) {
      leftHz = (next.markHz + next.spaceHz - spanHz) / 2;
      for (const marker of markers) {
        const hz = (marker.dataset.tone === 'Mark') !== next.reverse ? next.markHz : next.spaceHz;
        marker.style.left = `${100 * (hz - leftHz) / spanHz}%`;
        marker.firstElementChild.textContent = `${marker.dataset.tone} ${hz} Hz`;
      }
    }
    panel.hidden = !enabled;
    reverse.disabled = tx.busy();
    tx.update(next);
    reverse.checked = next.reverse;
    for (const button of controls) button.disabled = !tuning;
    frequency.textContent = dial
      ? `MAIN ${(dial / 1e6).toLocaleString(locale, {minimumFractionDigits: 6})} MHz${sideband ? ` · ${sideband}` : ''}`
      : 'MAIN';
    radio = next;
  }

  function receive(message) {
    if (message.type === 'rtty-reset') {
      afterCr = false;
      return;
    }
    if (!radio.enabled || message.band !== radio.band || message.dial_hz !== radio.dial ||
        typeof message.text !== 'string' || !message.text) return;

    const follow = output.scrollHeight - output.clientHeight - output.scrollTop < 4;
    const top = output.scrollTop;
    const text = afterCr ? message.text.replace(/^\n/, '') : message.text;
    afterCr = message.text.endsWith('\r');
    output.value = (output.value + text.replace(/\r\n?/g, '\n').replaceAll('\x07', '')).slice(-historyLimit);
    output.scrollTop = follow ? output.scrollHeight : top;
  }

  function addFrame(levels, halfSpan) {
    if (!radio.enabled || !radio.sideband || levels.length < 3 || !(halfSpan > 0)) return;
    const center = Math.floor(levels.length / 2);
    const binsPerHz = (radio.sideband === 'LSB' ? -1 : 1) * center / halfSpan;
    const first = center + leftHz * binsPerHz;
    const span = spanHz * binsPerHz;

    // The full-band display takes the peak over several FFT bins per column.
    // Use the narrow RTTY slice's own noise floor for its weaker individual bins.
    const start = Math.ceil(Math.min(first, first + span));
    const end = Math.floor(Math.max(first, first + span)) + 1;
    const bins = levels.slice(Math.max(0, start), Math.min(levels.length, end))
      .filter(level => level > minimumLevel).sort();
    if (bins.length >= 4) {
      const estimate = bins[Math.floor((bins.length - 1) * .35)] / 10;
      noiseFloor = noiseFloor === undefined ? estimate : noiseFloor + .15 * (estimate - noiseFloor);
    }

    const noise = Math.round(noiseFloor ?? style.lower + 5);
    const lower = Math.max(minimumLevel / 10, Math.min(style.lower, noise - 5));
    const upper = Math.max(lower + 1, Math.min(style.upper, noise + 18));
    if (!palette || paletteLower !== lower || paletteUpper !== upper) {
      palette = waterfallColors(style.color, lower, upper);
      paletteLower = lower;
      paletteUpper = upper;
    }
    drawWaterfallRow(canvas, context, row, pixels, palette, levels, first, span);
  }

  reverse.addEventListener('change', () => setReverse(reverse.checked));
  panel.querySelector('#rtty-clear').addEventListener('click', clearText);
  for (const button of controls) button.addEventListener('click', () => step(Number(button.dataset.rttyStep)));
  canvas.addEventListener('wheel', event => {
    if (!radio.tuning || !event.deltaY) return;
    event.preventDefault();
    const units = event.deltaMode === 1 ? 3 : (event.deltaMode === 2 ? 1 : 100);
    wheel -= event.deltaY / units;
    const steps = Math.trunc(wheel);
    wheel -= steps;
    if (steps) step(steps);
  }, {passive: false});
  canvas.addEventListener('keydown', event => {
    if (!radio.tuning) return;
    const direction = {ArrowLeft: -1, ArrowDown: -1, ArrowRight: 1, ArrowUp: 1}[event.key];
    if (!direction) return;
    event.preventDefault();
    step(direction);
  });
  return {
    addFrame, clearText, clearWaterfall, receive, update,
    busy: tx.busy, stop: tx.stop, keepAlive: tx.keepAlive, disconnect: tx.disconnect, receiveTx: tx.receive,
    setStyle(lower, upper, color) {
      if (style.color !== color) palette = undefined;
      style = {lower, upper, color};
    },
  };
}

function createRttyTx(panel, rx, {send, preferences, savePreferences, onTxChanged}) {
  const section = panel.querySelector('#rtty-send-controls');
  const output = section.querySelector('#rtty-tx-text');
  const status = section.querySelector('#rtty-tx-status');
  const toggle = section.querySelector('#rtty-tx-toggle');
  const sendPreset = section.querySelector('#rtty-preset-send');
  const slot = section.querySelector('#rtty-preset-slot');
  const level = section.querySelector('#rtty-tx-level');
  const levelValue = section.querySelector('#rtty-tx-level-value');
  const dialog = document.getElementById('rtty-preset-editor');
  const ownCall = dialog.querySelector('#rtty-own-call');
  const otherCall = dialog.querySelector('#rtty-other-call');
  const presets = [...dialog.querySelectorAll('textarea')];
  const saved = preferences.rttyPresets;
  ownCall.value = typeof saved?.own === 'string' ? saved.own : '';
  otherCall.value = typeof saved?.other === 'string' ? saved.other : '';
  for (const [index, preset] of presets.entries()) {
    preset.value = typeof saved?.texts?.[index] === 'string' ? saved.texts[index] : '';
  }
  if (['1', '2', '3', '4', '5'].includes(saved?.slot)) slot.value = saved.slot;
  if (Number.isInteger(preferences.rttyTxLevel) && preferences.rttyTxLevel >= 1 && preferences.rttyTxLevel <= 100) {
    level.value = preferences.rttyTxLevel;
  }

  let radio = {};
  let active = null;
  let nextId = 0, nextRequest = 0;
  let error = '', accepted = '', composing = false;

  function splitEnd(input) {
    const end = input.indexOf('§');
    return end < 0 ? {text: input, finish: false} : {text: input.slice(0, end), finish: true};
  }

  function selectedPreset() {
    const values = {'%': ownCall.value.trim(), '$': otherCall.value.trim(), '&': '\n'};
    return splitEnd(presets[Number(slot.value) - 1].value.replace(/[%$&]/g, key => values[key]));
  }

  function save() {
    preferences.rttyPresets = {own: ownCall.value, other: otherCall.value, slot: slot.value,
      texts: presets.map(preset => preset.value)};
    preferences.rttyTxLevel = Number(level.value);
    savePreferences();
    render();
  }

  function typing() {
    return active?.live && !active.stopping && !active.finishId;
  }

  function render() {
    const {text, finish} = selectedPreset();
    section.hidden = !radio.txSupported;
    toggle.textContent = translate(active ? 'Stop' : 'Start');
    toggle.dataset.active = String(!!active);
    toggle.disabled = active ? active.stopping : !radio.canSend;
    output.readOnly = !typing();
    level.disabled = !!active;
    levelValue.value = `${level.value} %`;
    sendPreset.disabled = !(typing() && (text.trim() || finish) || !active && radio.canSend && text.trim());
    const message = error || (active && (active.stopping || active.finishId ? 'RTTY beendet die Sendung …' :
      active.sending ? 'RTTY sendet …' : 'RTTY startet …'));
    setMessage(status, message || '');
    status.hidden = !message;
    status.classList.toggle('error', !!error);
  }

  function drawText() {
    if (!composing) {
      output.value = accepted;
      output.setSelectionRange(output.value.length, output.value.length);
      output.scrollTop = output.scrollHeight;
    }
  }

  function reset(nextError = '') {
    clearTimeout(active?.timer);
    active = null;
    composing = false;
    error = nextError;
    drawText();
    render();
  }

  function stop() {
    if (!active || active.stopping) return;
    active.stopping = true;
    send({op: 'rtty_tx_stop', id: active.id});
    render();
  }

  function begin(text) {
    if (active || !radio.txSupported || !radio.canSend) return;
    const id = ++nextId;
    if (!send({op: 'rtty_tx_start', id, dial_hz: radio.dial, level: Number(level.value), text})) return;
    active = {id, live: text === undefined, sending: false, stopping: false, finishId: 0};
    active.timer = setTimeout(() => {
      if (active?.id === id && !active.sending) {
        stop();
        reset('Keine Antwort von RTTY-TX.');
        onTxChanged();
      }
    }, 6000);
    accepted = error = '';
    drawText();
    onTxChanged();
    if (typing()) output.focus({preventScroll: true});
  }

  function write({text, finish}) {
    if (!typing() || (!text && !finish)) return;
    const requestId = ++nextRequest;
    if (send({op: 'rtty_tx_write', id: active.id, request_id: requestId, text, finish}) && finish) {
      active.finishId = requestId;
      render();
    }
  }

  function receive(message) {
    if (!active || message.id !== active.id) return;
    if (message.type === 'rtty-tx-state') {
      if (message.sending) {
        clearTimeout(active.timer);
        active.sending = true;
        render();
      } else {
        reset(message.text || '');
        onTxChanged();
      }
      return;
    }
    const opening = message.request_id == null;
    if (!message.ok && opening) {
      reset(message.text);
      onTxChanged();
      return;
    }
    if (active.stopping) return;
    if (message.ok) {
      accepted = (accepted + message.text).slice(-historyLimit);
      drawText();
      error = '';
    } else {
      error = message.text;
      if (message.request_id === active.finishId) active.finishId = 0;
    }
    render();
  }

  toggle.onclick = () => active ? stop() : begin();
  sendPreset.onclick = () => {
    const preset = selectedPreset();
    if (active) write(preset);
    else if (preset.text.trim()) begin(preset.text);
  };
  section.querySelector('#rtty-preset-edit').onclick = () => dialog.showModal();
  level.oninput = save;
  slot.onchange = save;
  dialog.oninput = save;
  dialog.addEventListener('keydown', event => {
    if (event.code === 'Space' || event.key === ' ') event.stopPropagation();
  });
  rx.addEventListener('dblclick', () => {
    const {value, selectionStart, selectionEnd} = rx;
    if (!/^[A-Z0-9]+$/i.test(value.slice(selectionStart, selectionEnd))) return;
    let start = selectionStart, end = selectionEnd;
    while (start > 0 && /[A-Z0-9/]/i.test(value[start - 1])) start--;
    while (end < value.length && /[A-Z0-9/]/i.test(value[end])) end++;
    const call = value.slice(start, end).toUpperCase();
    if (call.length <= otherCall.maxLength && /\d[A-Z]/.test(call) && /^[A-Z0-9]+(?:\/[A-Z0-9]+)*$/.test(call)) {
      otherCall.value = call;
      save();
    }
  });

  output.addEventListener('beforeinput', event => {
    if (event.isComposing || !event.cancelable) return;
    event.preventDefault();
    if (event.inputType === 'insertLineBreak' || event.inputType === 'insertParagraph') write(splitEnd('\n'));
    else if (event.inputType === 'insertText' && event.data) write(splitEnd(event.data));
  });
  output.addEventListener('paste', event => {
    event.preventDefault();
    write(splitEnd(event.clipboardData?.getData('text/plain') || ''));
  });
  output.addEventListener('drop', event => event.preventDefault());
  output.addEventListener('compositionstart', () => { composing = true; });
  output.addEventListener('compositionend', event => {
    composing = false;
    if (event.data) write(splitEnd(event.data));
    drawText();
  });
  output.addEventListener('input', event => {
    if (event.isComposing || composing) return;
    if (event.inputType === 'insertText' && event.data) write(splitEnd(event.data));
    drawText();
  });

  return {
    busy: () => !!active,
    update(next) { radio = next; render(); },
    receive, stop,
    keepAlive() { if (active && !active.stopping) send({op: 'rtty_tx_keepalive', id: active.id}); },
    disconnect() { reset(active ? 'RTTY-Verbindung unterbrochen.' : ''); },
  };
}
