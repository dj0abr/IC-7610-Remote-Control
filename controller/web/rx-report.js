import {locale, translate} from '/i18n.js';
import {analyzeScan, combNotes, combSummary, idealGain, interpretation, number, pairStatus,
  preampName, recommendationText, span} from '/rx-measurements.js';

const margin = 16;
const pageWidth = 210;
const width = pageWidth - 2 * margin;
const bottom = 274;
const ink = '#163746';
const muted = '#50616f';
const accent = '#006f8a';
const lineColors = {reference: '#00769a', antenna: '#ac5117'};
let pdfLibrary;

function loadPdfLibrary() {
  pdfLibrary ??= new Promise((resolve, reject) => {
    const script = document.createElement('script');
    script.src = '/jspdf-4.2.1.min.js';
    script.onload = () => resolve(window.jspdf.jsPDF);
    script.onerror = () => {
      script.remove();
      reject(new Error('jsPDF'));
    };
    document.head.append(script);
  }).catch(error => {
    pdfLibrary = undefined;
    throw error;
  });
  return pdfLibrary;
}

const pdfText = value => String(value).replaceAll('Ω', 'Ohm').replace(/[–—]/g, '-').replaceAll('\u202f', ' ');
const dateText = date => Number.isFinite(date?.getTime()) ? new Intl.DateTimeFormat(locale, {
  dateStyle: 'medium', timeStyle: 'medium',
}).format(date) : '-';
const columns = definitions => definitions.map(([label, mm]) => ({label: translate(label), mm}));

function frequencyScale(rows, measuredLow, measuredHigh) {
  let low = Infinity;
  let high = -Infinity;
  for (const {tracks} of rows) {
    for (const {reference, antenna} of tracks) {
      for (const lines of [reference, antenna]) {
        if (lines.length) {
          low = Math.min(low, lines[0]);
          high = Math.max(high, lines.at(-1));
        }
      }
    }
  }
  const targetStep = Math.max(1, (high - low) / 5);
  const unit = 10 ** Math.floor(Math.log10(targetStep));
  const step = [1, 2, 5, 10].find(factor => factor * unit >= targetStep) * unit;
  // Leave room for the line markers at the ends, including values on exact tick boundaries.
  const pad = (high - low) * 0.025;
  const first = Math.max(measuredLow, Math.floor((low - pad) / step) * step);
  const last = Math.min(measuredHigh, Math.ceil((high + pad) / step) * step);
  const start = Math.ceil(first / step);
  const end = Math.floor(last / step);
  const ticks = Array.from({length: end - start + 1}, (_, index) => (start + index) * step);
  return {first, last, ticks, digits: Math.max(0, Math.ceil(Math.log10(1e6 / step)))};
}

function createLayout(doc) {
  let y = 24;
  let section = '';

  function font(size, bold = false, color = ink) {
    doc.setFont('helvetica', bold ? 'bold' : 'normal');
    doc.setFontSize(size);
    doc.setTextColor(color);
  }

  function newPage() {
    doc.addPage();
    y = 24;
    if (section) {
      font(13, true);
      doc.text(pdfText(section), margin, y);
      y += 9;
    }
  }

  function reserve(height) {
    if (y + height > bottom) newPage();
  }

  function heading(text, size = 14) {
    reserve(15);
    font(size, true);
    doc.text(pdfText(text), margin, y + 4);
    y += size >= 20 ? 13 : 9;
  }

  function paragraph(text, options = {}) {
    const {size = 10, color = ink, bold = false, after = 3} = options;
    const lineHeight = size * 0.43;
    font(size, bold, color);
    const lines = doc.splitTextToSize(pdfText(text), width);
    reserve(lines.length * lineHeight + after);
    font(size, bold, color);
    doc.text(lines, margin, y + lineHeight * .8);
    y += lines.length * lineHeight + after;
  }

  function table(fields, rows) {
    if (!rows.length) return;
    const size = 8.5;
    const lineHeight = 3.65;
    function prepare(values, header) {
      font(size, header);
      const texts = values.map((value, index) => doc.splitTextToSize(pdfText(value), fields[index].mm - 4));
      return {texts, height: Math.max(...texts.map(lines => lines.length)) * lineHeight + 3};
    }
    function draw(row, header, index) {
      doc.setFillColor(header ? '#deedf1' : index % 2 ? '#f5f8fa' : '#ffffff');
      doc.rect(margin, y, width, row.height, 'F');
      font(size, header);
      let x = margin;
      row.texts.forEach((lines, index) => {
        doc.text(lines, x + 2, y + 3.8, {lineHeightFactor: lineHeight / (size * 0.352778)});
        x += fields[index].mm;
      });
      y += row.height;
    }

    const header = prepare(fields.map(field => field.label), true);
    rows.forEach((values, index) => {
      const row = prepare(values, false);
      if (y + row.height + (index === 0 ? header.height : 0) > bottom) {
        newPage();
        draw(header, true, 0);
      } else if (index === 0) {
        draw(header, true, 0);
      }
      draw(row, false, index);
    });
    y += 5;
  }

  function combChart(patterns, measuredLow, measuredHigh) {
    const rows = patterns.map((comb, index) => ({...comb, index: index + 1})).filter(comb => comb.tracks?.length);
    if (!rows.length) return false;
    const previousSection = section;
    next('Störkämme über der Frequenz');
    const {first, last, ticks, digits} = frequencyScale(rows, measuredLow, measuredHigh);
    const x0 = margin + 39;
    const x1 = pageWidth - margin - 6;
    const x = frequency => x0 + (frequency - first) / (last - first) * (x1 - x0);
    const rowHeight = 12;
    const legendHeight = 8;
    const axisHeight = 12;
    const lanes = [
      {key: 'reference', label: '50 Ω', legend: translate('50-Ω-Abschluss'), offset: 3.5},
      {key: 'antenna', label: translate('Ant.'), legend: translate('Antenne'), offset: 8.5},
    ];

    function drawBatch(batch) {
      for (const [index, lane] of lanes.entries()) {
        const left = x0 + index * 52;
        doc.setDrawColor(lineColors[lane.key]);
        doc.setLineWidth(0.35);
        doc.line(left, y + 2.5, left, y + 5.5);
        font(8.5, false, muted);
        doc.text(pdfText(lane.legend), left + 2.5, y + 5);
      }
      y += legendHeight;
      const base = y + batch.length * rowHeight;
      for (const [index, comb] of batch.entries()) {
        if (comb.index % 2 === 1) {
          doc.setFillColor('#f2f7f9');
          doc.rect(margin, y + index * rowHeight, width, rowHeight, 'F');
        }
      }
      doc.setDrawColor('#cadade');
      doc.setLineWidth(0.13);
      for (const tick of ticks) doc.line(x(tick), y, x(tick), base + 1.5);
      doc.line(x0, base, x1, base);
      for (const [index, comb] of batch.entries()) {
        const top = y + index * rowHeight;
        font(8.5, true);
        doc.text(translate('Kamm {number}', {number: comb.index}), margin + 2, top + 6.8);
        for (const lane of lanes) {
          const center = top + lane.offset;
          font(8, false, lineColors[lane.key]);
          doc.text(pdfText(lane.label), x0 - 3, center + 1, {align: 'right'});
          doc.setDrawColor('#d2dfe4');
          doc.setLineWidth(0.13);
          doc.line(x0, center, x1, center);

          doc.setDrawColor(lineColors[lane.key]);
          doc.setLineWidth(0.28);
          const doublet = comb.tracks.length === 2;
          for (const [track, lines] of comb.tracks.entries()) {
            const middle = center + (doublet ? (track === 0 ? -1.05 : 1.05) : 0);
            const halfHeight = doublet ? 0.76 : 1.48;
            for (const frequency of lines[lane.key]) doc.line(x(frequency), middle - halfHeight, x(frequency), middle + halfHeight);
          }
        }
      }
      font(8, false, muted);
      for (const tick of ticks) doc.text(number(tick / 1e6, digits), x(tick), base + 5, {align: 'center'});
      doc.text(translate('Frequenz (MHz)'), (x0 + x1) / 2, base + 9.5, {align: 'center'});
      y = base + axisHeight;
    }

    for (let firstRow = 0; firstRow < rows.length;) {
      reserve(rowHeight + legendHeight + axisHeight);
      const capacity = Math.max(1, Math.floor((bottom - y - legendHeight - axisHeight) / rowHeight));
      drawBatch(rows.slice(firstRow, firstRow + capacity));
      firstRow += capacity;
    }
    section = previousSection;
    if (rows.some(comb => comb.tracks.length === 2)) {
      paragraph(translate('Bei Doppellinien erscheinen die beiden Reihen innerhalb jeder Spur versetzt.'), {size: 8.5, color: muted});
    }
    return true;
  }

  function next(title, fresh = false) {
    section = translate(title);
    if (fresh || y + 45 > bottom) newPage();
    else heading(section);
  }

  function finish() {
    const pages = doc.getNumberOfPages();
    for (let page = 1; page <= pages; ++page) {
      doc.setPage(page);
      doc.setFillColor(accent);
      doc.rect(margin, 12, 14, 1.3, 'F');
      font(8, true, muted);
      doc.text('kmcontrol  /  IC-7610', margin + 18, 13.2);
      doc.setDrawColor('#bdd1d9');
      doc.line(margin, 281, pageWidth - margin, 281);
      doc.text(pdfText(translate('Stationsmessung')), margin, 287);
      doc.text(`${page} / ${pages}`, pageWidth - margin, 287, {align: 'right'});
    }
  }

  return {heading, paragraph, table, combChart, next, finish};
}

export async function buildRxReport(scan) {
  const JsPdf = await loadPdfLibrary();
  const doc = new JsPdf({format: 'a4', unit: 'mm', compress: true, putOnlyUsedFonts: true});
  doc.setProperties({title: translate('Stationsmessung'), subject: 'IC-7610 / kmcontrol', creator: 'kmcontrol'});
  const {heading, paragraph, table, combChart, next, finish} = createLayout(doc);
  const {pairs, summaries} = analyzeScan(scan);
  heading(translate('Stationsmessung'), 24);
  paragraph(span(scan.lowHz, scan.highHz), {size: 15, bold: true, color: accent});
  paragraph(translate('SUB-Eingang {port} · Messfenster bis {width} · {seconds} s je Aufnahme', {
    port: scan.port ?? '-',
    width: number(scan.stepHz / 1e6, 3, 'MHz'),
    seconds: number(scan.seconds, 0),
  }), {color: muted});
  paragraph(translate('50-Ω-Durchlauf {ref} · Antennendurchlauf {ant}', {
    ref: dateText(scan.referenceStarted), ant: dateText(scan.antennaStarted),
  }), {color: muted});
  const complete = scan.referenceComplete && scan.antennaComplete;
  paragraph(translate(complete ? 'Beide Durchläufe abgeschlossen' : 'Messreihe unvollständig'), {bold: true, color: accent});
  for (const error of [...new Set(scan.errors)]) paragraph(translate(error), {color: muted});
  heading(translate('Störkammerkennung'));
  paragraph(combSummary(scan.combs), {color: muted});
  let hasChart = false;
  if (scan.combs?.patterns.length) {
    table(columns([['Kamm', 14], ['Abstand Hz', 28], ['Frequenzbereich', 44], ['Treffer 50 Ω / Antenne', 28],
      ['Hinweis', 64]]), scan.combs.patterns.map((comb, index) => [
      String(index + 1), number(comb.spacing, 0), span(comb.low, comb.high),
      `${number(comb.ref, 0)} / ${number(comb.ant, 0)}`, combNotes(comb),
    ]));
    hasChart = combChart(scan.combs.patterns, scan.lowHz, scan.highHz);
  } else if (scan.combs) {
    paragraph(translate('Kein belastbarer Störkamm gefunden.'));
  }
  paragraph(translate('Eine am 50-Ω-Abschluss sichtbare Linie kann im höheren Antennenrauschen untergehen. Die Treffer zählen nur Linien oberhalb des jeweiligen Rauschbodens.'));
  paragraph(translate('Linien am 50-Ω-Abschluss können im Gerät entstehen oder in den Messaufbau einstrahlen. Zusätzliche Linien an der Antenne können Sender, lokale Störer oder Mischprodukte sein.'));

  if (complete) {
    if (hasChart) next('Vorverstärker im Betrieb');
    else heading(translate('Vorverstärker im Betrieb'));
    paragraph(translate('Empfohlen wird die niedrigste bestätigte Stufe mit mindestens 10 dB Rauschzunahme. Dann könnte ein idealer Empfänger höchstens rund 0,46 dB gewinnen.'));
    paragraph(translate('Unter 10 dB erscheint die beste gemessene Stufe. Bei einem Band aus mehreren Fenstern zählt für jede Stufe der kleinste Wert im gemessenen Teil des Bands.'));
    table(columns([['Bereich', 44], ['P.AMP', 38], ['Zunahme dB', 21], ['Max. Gewinn dB', 23], ['Bewertung', 52]]),
      summaries.map(({band, low, high, recommendation, delta}) => [
        [band, span(low, high)].filter(Boolean).join(' · '), recommendationText(recommendation), number(delta),
        number(idealGain(delta), 3), translate(interpretation(delta)),
      ]));
  } else {
    paragraph(translate('Für eine Empfehlung braucht es beide Durchläufe. Die erfassten Einzelwerte stehen im Bericht.'));
  }
  next('Messwerte je Frequenzfenster', !hasChart);
  paragraph(translate('Die Rauschdichte in dBFS/Hz beschreibt den typischen digitalen Pegel pro Hertz. Die Rauschzunahme ist der Antennenwert minus der 50-Ω-Wert bei derselben Einstellung.'));
  table(columns([['Fenster / P.AMP', 44], ['50 Ω dBFS/Hz', 23], ['Ant. dBFS/Hz', 23], ['Zunahme dB', 19],
    ['Max. Gewinn dB', 21], ['Bewertung', 48]]), pairs.map(pair => [
    `${span(pair.low, pair.high)} · ${preampName(pair.preamp)}`, number(pair.ref?.noise_density_dbfs_hz),
    number(pair.ant?.noise_density_dbfs_hz), number(pair.delta), number(idealGain(pair.delta), 3),
    translate(pairStatus(pair) || interpretation(pair.delta)),
  ]));

  next('Messmethode und Grenzen');
  paragraph(translate('Die Leistung wird über Hann-FFT-Fenster gemittelt. Der Median der Bins im Messfenster schätzt die Rauschdichte und hält den Einfluss einzelner schmaler Linien klein. Breitbandige Störungen gehen in den Rauschboden ein.'));
  paragraph(translate('Für jede Aufnahme sind RF GAIN Maximum, AGC Aus, ATT 0 dB, IP+ Aus und DIGI-SEL Aus über CI-V bestätigt. SUB wird je Fenster abgestimmt. Der PDF-Bericht weist nicht bestätigte Stufen und digitale Anschläge aus.'));
  const first = pairs.find(pair => pair.ref?.bin_hz || pair.ant?.bin_hz);
  const reading = first?.ref?.bin_hz ? first.ref : first?.ant;
  paragraph(translate('I/Q-Abtastrate {rate}. FFT-Raster {bin}. Bei einer SUB-Mitte im Messbereich bleibt jeweils ein Streifen von ±{guard} um die Mitte bei der Auswertung ausgespart.', {
    rate: number(scan.sampleRate / 1e6, 2, 'MS/s'), bin: number(reading?.bin_hz, 2, 'Hz'),
    guard: number(reading?.dc_guard_hz, 0, 'Hz'),
  }));
  paragraph(translate('Die Kammsuche nutzt sämtliche erkannten Linien ab 12 dB über dem lokalen FFT-Rauschboden. Wiederholte Treffer über mehrere P.AMP-Stufen zählen pro Anschluss nur einmal. Geclippte Aufnahmen bleiben bei der Kammsuche außen vor.'));
  paragraph(translate('Abschnitte mit passendem Linienabstand und demselben Frequenzraster werden zusammengefasst. Die angezeigten Abstände sind auf ganze Hertz gerundet.'));
  paragraph(translate('Ein Histogramm der paarweisen Linienabstände liefert Kandidaten. Eine lineare Regression prüft das Frequenzraster. Die Auswertung verlangt mindestens vier passende Linien und lässt fehlende Zähne zu. Bei Doppellinien haben zwei benachbarte Reihen einen gemeinsamen Abstand. Ein passender RX-Taktabstand ist ein Hinweis auf die Ursache.'));
  paragraph(translate('Der maximale Gewinn schätzt ab, was ein idealer rauschfreier Empfänger noch bringen könnte. Die Rechnung behandelt das gesamte 50-Ω-Rauschen als Empfängeranteil. Da der Abschluss selbst thermisch rauscht, ist der Gewinn konservativ nach oben abgeschätzt. Bei 10 dB Rauschzunahme sind es etwa 0,46 dB, bei 20 dB etwa 0,044 dB.'));
  paragraph(translate('Ein hoher Antennenrauschpegel kann auch auf lokale Störungen hinweisen. Die Vorverstärkerempfehlung beschreibt die Empfindlichkeit unter den gemessenen Bedingungen. Die tatsächlich nutzbare Reserve bei sehr starken Signalen kann je nach Stufe unterschiedlich sein.'));
  finish();
  return doc.output('blob');
}
