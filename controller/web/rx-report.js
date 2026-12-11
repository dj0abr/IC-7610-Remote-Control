import {locale, translate} from '/i18n.js';
import {describeCarrier, drawCloud, drawHistogram, number, paperPlot, settings} from '/rx-measurements.js';
import {calibrationRows, compressionText, drawGeneratorChart, imageText, linearityCurves,
  linearSeries, profileText, responseCurves, responseSeries, toneState} from '/rx-generator.js';

const margin = 16;
const pageWidth = 210;
const contentWidth = pageWidth - 2 * margin;
const noValue = '-';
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

function textValue(value, digits, unit = '') {
  return Number.isFinite(value) ? number(value, digits, unit) : noValue;
}

function title(doc, value, x, y, fontSize = 12) {
  doc.setFont('helvetica', 'bold');
  doc.setFontSize(fontSize);
  doc.setTextColor('#163746');
  doc.text(typeof value === 'string' ? value.replaceAll('Ω', 'Ohm') : value, x, y);
}

function body(doc, value, x, y, fontSize = 9) {
  doc.setFont('helvetica', 'normal');
  doc.setFontSize(fontSize);
  doc.setTextColor('#283c49');
  doc.text(typeof value === 'string' ? value.replaceAll('Ω', 'Ohm') : value, x, y);
}

function paragraph(doc, value, x, y, width = contentWidth) {
  doc.setFont('helvetica', 'normal');
  doc.setFontSize(9);
  body(doc, doc.splitTextToSize(value.replaceAll('Ω', 'Ohm'), width), x, y, 9);
}

function table(doc, columns, rows, x, y, rowHeight, fontSize = 8.5) {
  const width = columns.reduce((total, column) => total + column.width, 0);
  [columns.map(column => column.label), ...rows].forEach((row, rowIndex) => {
    const top = y + rowHeight * rowIndex;
    doc.setFillColor(rowIndex === 0 ? '#deedf1' : rowIndex % 2 ? '#f5f8fa' : '#ffffff');
    doc.rect(x, top, width, rowHeight, 'F');
    let left = x;
    row.forEach((value, index) => {
      const column = columns[index];
      const right = column.align === 'right';
      doc.setFont('helvetica', rowIndex === 0 ? 'bold' : 'normal');
      doc.setFontSize(fontSize);
      doc.setTextColor('#283c49');
      doc.text(value.replaceAll('Ω', 'Ohm'), right ? left + column.width - 1.5 : left + 1.5, top + rowHeight * 0.72,
        {align: right ? 'right' : 'left'});
      left += column.width;
    });
  });
}

function column(label, width, align = 'left') {
  return {label: translate(label), width, align};
}

function groupFrequencies(frequencies, records) {
  return [...new Set([...frequencies, ...records.map(run => run.center_hz)])]
    .map(hz => ({hz, runs: records.filter(run => run.center_hz === hz)}));
}

function frequencyLabel(hz) {
  return number(hz / 1e6, 6, 'MHz');
}

function dateLabel(date) {
  return new Intl.DateTimeFormat(locale, {
    year: 'numeric', month: '2-digit', day: '2-digit',
    hour: '2-digit', minute: '2-digit', second: '2-digit', timeZoneName: 'short',
  }).format(date);
}

function summaryPage(doc, groups, records, started, finished, error) {
  title(doc, translate('RX-Messbericht'), margin, 32, 28);
  body(doc, 'Icom IC-7610  /  SUB  /  50 Ohm', margin, 42, 12);
  body(doc, translate('Beginn {start} · Ende {end}', {start: dateLabel(started), end: dateLabel(finished)}), margin, 54);
  const completed = records.filter(run => run.result).length;
  const skipped = records.filter(run => run.skipped).length;
  body(doc, translate('{completed} gemessen · {skipped} vom Gerät nicht bestätigt',
    {completed, skipped}), margin, 62, 10);

  let y = 81;
  if (error) {
    title(doc, translate('Unvollständige Messreihe'), margin, y);
    paragraph(doc, translate(error), margin, y + 6);
    y += 24;
  }
  title(doc, translate('Rauschpegel bei ATT 0 dB und IP+ Aus'), margin, y);
  const overviewColumns = [
    column('Messfrequenz', 35), column('Gemessen', 25, 'right'),
    column('P.AMP Aus', 39, 'right'), column('P.AMP 1', 39, 'right'), column('P.AMP 2', 40, 'right'),
  ];
  table(doc, overviewColumns, groups.map(({hz, runs}) => [
    frequencyLabel(hz),
    String(runs.filter(run => run.result).length),
    ...[0, 1, 2].map(preamp => textValue(runs.find(run => run.preamp === preamp &&
      run.attenuator_db === 0 && !run.ip_plus)?.result?.noise_floor_dbfs, 1, 'dBFS')),
  ]), margin, y + 5, 6);
  y += 5 + 6 * (groups.length + 1) + 15;

  title(doc, translate('Messbedingungen und Auswertung'), margin, y);
  paragraph(doc, translate('Je bestätigter Kombination wurden zwei Sekunden SUB-I/Q aufgezeichnet. P.AMP Aus/1/2, ATT 0/6 dB und IP+ Aus/Ein wurden kombiniert. DIGI-SEL war ausgeschaltet. Die Werte sind auf den digitalen Vollpegel bezogen.'), margin, y + 7);
  paragraph(doc, translate('Der Rauschpegel ist der Median des gemittelten Hann-FFT-Spektrums. I/Q-RMS enthält die gesamte Leistung nach Abzug des DC-Offsets. Die I/Q-Amplituden- und Phasenabweichung sind aus der Rauschprobe geschätzt.'), margin, y + 25);
  paragraph(doc, translate('Die Punktwolken verwenden dieselbe Skala für I und Q. Die Achsenbereiche passen sich je Messlauf an. Der markierte Punkt zeigt den Mittelwert.'), margin, y + 43);
  if (records.some(run => run.correction)) {
    title(doc, translate('Trägerkorrektur bei 1,8 und 3,5 MHz'), margin, y + 62, 10);
    paragraph(doc, translate('Zusätzlich zur Rohmessung wurde dieselbe Aufnahme nach Abzug des Störträgers ausgewertet. Das FFT-Maximum in der Nähe von 122,88 MHz / 90 bzw. dessen zweiter Harmonischen liefert die Startfrequenz. Aus den I/Q-Samples wurden Frequenz und komplexe Amplitude des Trägers bestimmt.'), margin, y + 68);
  }
}

function frequencyTables(doc, groups) {
  const columns = [
    column('P.AMP', 16), column('ATT', 15), column('IP+', 13), column('Rauschen dBFS', 28, 'right'),
    column('RMS dBFS', 23, 'right'), column('DC I/Q (LSB)', 34, 'right'),
    column('I/Q dB', 24, 'right'), column('Phase °', 25, 'right'),
  ];
  for (let index = 0; index < groups.length; index += 2) {
    doc.addPage();
    title(doc, translate('Messwerte je Frequenz'), margin, 29, 17);
    groups.slice(index, index + 2).forEach(({hz, runs}, slot) => {
      const y = 45 + slot * 106;
      title(doc, frequencyLabel(hz), margin, y);
      if (runs.length === 0) {
        body(doc, translate('Diese Frequenz wurde nicht gemessen.'), margin, y + 6);
        return;
      }
      const rows = runs.map(run => {
        const data = run.result;
        if (!data) {
          return [...settings(run), run.skipped ? translate('Nicht bestätigt') : translate('Offen')];
        }
        return [...settings(run),
          textValue(data.noise_floor_dbfs, 1), textValue(data.rms_dbfs, 1),
          `${textValue(data.dc_i, 2)} / ${textValue(data.dc_q, 2)}`,
          textValue(data.amplitude_db, 3), textValue(data.phase_deg, 3)];
      });
      table(doc, columns, rows, margin, y + 4, 5.2);
    });
  }
}

function detailPlots(doc, data, y, canvas) {
  title(doc, translate('I/Q-Punktwolke'), margin, y + 14, 8.5);
  drawCloud(canvas, data, paperPlot);
  doc.addImage(canvas.toDataURL('image/jpeg', 0.88), 'JPEG', margin, y + 15, 75, 46.875);
  title(doc, translate('Histogramm der I/Q-Samples'), margin, y + 67, 8.5);
  drawHistogram(canvas, data, paperPlot);
  doc.addImage(canvas.toDataURL('image/jpeg', 0.88), 'JPEG', margin, y + 68, 75, 46.875);
  doc.setFillColor(paperPlot.i);
  doc.rect(margin + 57, y + 65, 1.8, 1.8, 'F');
  body(doc, 'I', margin + 60, y + 67, 8);
  doc.setFillColor(paperPlot.q);
  doc.rect(margin + 65, y + 65, 1.8, 1.8, 'F');
  body(doc, 'Q', margin + 68, y + 67, 8);

}

function correctedBlock(doc, run, y, canvas) {
  const corrected = run.correction;
  title(doc, translate(corrected.status === 'removed' ? 'Auswertung nach Trägerabzug' : 'Trägerkorrektur'), margin, y, 12);
  body(doc, describeCarrier(corrected), margin, y + 6, 8.5);
  if (corrected.status !== 'removed') return;

  detailPlots(doc, corrected, y, canvas);
  const drop = Number.isFinite(run.result.rms_dbfs) && Number.isFinite(corrected.rms_dbfs)
    ? run.result.rms_dbfs - corrected.rms_dbfs : null;
  table(doc, [column('Messwert', 63), column('Wert', 34, 'right')], [
    [translate('I/Q-RMS roh'), textValue(run.result.rms_dbfs, 1, 'dBFS')],
    [translate('I/Q-RMS korrigiert'), textValue(corrected.rms_dbfs, 1, 'dBFS')],
    [translate('RMS-Abnahme'), textValue(drop, 1, 'dB')],
    [translate('Trägerfrequenz'), textValue(corrected.carrier_hz, 2, 'Hz')],
    [translate('Trägerpegel'), textValue(corrected.carrier_dbfs, 1, 'dBFS')],
    ['I (t = 0)', textValue(corrected.amplitude_i, 2, 'LSB')],
    ['Q (t = 0)', textValue(corrected.amplitude_q, 2, 'LSB')],
  ], 97, y + 11, 4.25);
  paragraph(doc, translate('Beide Auswertungen verwenden dieselben Samples. Die Diagramme skalieren ihre Achsen separat.'),
    97, y + 51, 97);
}

function detailBlock(doc, run, y, canvas) {
  const data = run.result;
  const [preamp, att, ipPlus] = settings(run);
  title(doc, `${frequencyLabel(data.center_hz)}  ·  P.AMP ${preamp}  ·  ATT ${att}  ·  IP+ ${ipPlus}`, margin, y, 12);
  const description = run.correction ? 'Rohmessung · {seconds} s · {samples} I/Q-Samples · FFT-Raster {bin} Hz'
    : '{seconds} s · {samples} I/Q-Samples · FFT-Raster {bin} Hz';
  body(doc, translate(description, {
    seconds: number(data.sample_count / data.sample_rate, 1), samples: number(data.sample_count, 0),
    bin: number(data.bin_hz, 2),
  }), margin, y + 6, 8.5);

  detailPlots(doc, data, y, canvas);

  const x = 97;
  table(doc, [column('Messwert', 63), column('Wert', 34, 'right')], [
    [translate('Digitaler Rauschpegel'), textValue(data.noise_floor_dbfs, 1, 'dBFS')],
    [translate('I/Q-RMS ohne DC'), textValue(data.rms_dbfs, 1, 'dBFS')],
    ['DC I', textValue(data.dc_i, 3, 'LSB')],
    ['DC Q', textValue(data.dc_q, 3, 'LSB')],
    [translate('I/Q-Amplitudenabweichung'), textValue(data.amplitude_db, 3, 'dB')],
    [translate('I/Q-Phasenabweichung'), textValue(data.phase_deg, 3, '°')],
  ], x, y + 11, 4.25);

  title(doc, translate('Störlinien (Spurs)'), x, y + 48, 9);
  if (!data.spurs.length) {
    paragraph(doc, translate('Keine Störlinie ab {margin} dB über dem lokalen Rauschboden gefunden.',
      {margin: data.spur_margin_db}), x, y + 53, 97);
    return;
  }
  table(doc, [column('Frequenz Hz', 28, 'right'), column('Offset Hz', 23, 'right'),
    column('dBFS', 20, 'right'), column('Über Boden dB', 26, 'right')], data.spurs.map(spur => [
    textValue(data.center_hz + spur.offset_hz, 0), textValue(spur.offset_hz, 1),
    textValue(spur.dbfs, 1), textValue(spur.above_floor_db, 1),
  ]), x, y + 51, 4.3, 8);
}

async function generatorPages(doc, canvas, rawRuns, jobs) {
  function page(heading, setup) {
    doc.addPage();
    title(doc, translate(heading), margin, 30, 17);
    paragraph(doc, translate(setup), margin, 39);
  }

  const calibration = calibrationRows(rawRuns, jobs);
  if (calibration.length) {
    page('Pegelkalibrierung und Rauschzahl', 'SUB 14,000 MHz · unmodulierter Generatorträger 14,050 MHz. Der Referenzpegel gilt am SUB-Antenneneingang.');
    const generator = calibration.find(item => Number.isFinite(item.run.generator_dbm));
    if (generator) body(doc, `${translate('Referenzpegel')} ${textValue(generator.run.generator_dbm, 1, 'dBm')}`, margin, 51);
    table(doc, [column('P.AMP / ATT / IP+', 31), column('Träger dBFS', 23, 'right'), column('K dB', 15, 'right'),
      column('dBm/Hz', 22, 'right'), column('dBm / 1 kHz', 23, 'right'), column('NF dB', 15, 'right'), column('Status', 49)],
    calibration.map(({run, k, density, nf, noiseKHz, state}) => [
      settings(run).join(' / '), textValue(run.signal_dbfs, 1), textValue(k, 1), textValue(density, 1),
      textValue(noiseKHz, 1), textValue(nf, 1), state,
    ]), margin, 56, 6, 8);
    const y = 56 + 6 * (calibration.length + 1) + 10;
    body(doc, 'K = P(I/Q, dBFS) - P(Generator, dBm)', margin, y);
    body(doc, 'N(Eingang, dBm/Hz) = N(I/Q, dBFS/Hz) - K', margin, y + 6);
    body(doc, 'NF (dB) = N(Eingang, dBm/Hz) + 174', margin, y + 12);
    paragraph(doc, translate('Rauschdichte im 5-kHz-Fenster um 14,050 MHz mit Hann-Messbandbreite. NF geschätzt bei 290 K aus gepaarten Aufnahmen mit bestätigtem RF-Gain Maximum und AGC Aus. Der Träger muss mindestens 30 dB über dem lokalen FFT-Rauschboden liegen.'), margin, y + 22);
  }

  canvas.width = 910;
  canvas.height = 370;
  const curves = linearityCurves(jobs);
  if (curves.length) {
    page('Linearität und Kompression', 'SUB 14,000 MHz · Generator 14,050 MHz. Der Referenzpegel wurde je Messpunkt manuell gesetzt.');
    table(doc, [column('Profil', 75), column('1-dB-Kompression', 57, 'right'), column('I/Q-Vollaussteuerung', 46, 'right')],
      curves.map(curve => [profileText(curve.profile), compressionText(curve), textValue(curve.clip, 1, 'dBm')]), margin, 52, 6);
    const y = 52 + 6 * (curves.length + 1) + 10;
    paragraph(doc, translate('Die gestrichelte Referenz verwendet den Median des Verstärkungsmaßes der drei niedrigsten gültigen Punkte. Eine Kompression wird als Intervall zwischen den gemessenen Pegeln angegeben. I/Q-Vollaussteuerung bezeichnet Anschläge im digitalen Sampleformat.'), margin, y);
    for (const curve of curves) {
      doc.addPage();
      title(doc, profileText(curve.profile), margin, 28, 14);
      body(doc, `P1dB ${compressionText(curve)}`, margin, 36, 9);
      if (curve.runs.some(run => Number.isFinite(run.signal_dbfs))) {
        drawGeneratorChart(canvas, linearSeries(curve, true),
          {xLabel: translate('Generator am Eingang (dBm)'), yLabel: 'dBFS', xRange: [-100, -40], paper: true});
        doc.addImage(canvas.toDataURL('image/jpeg', 0.88), 'JPEG', margin, 40, contentWidth, contentWidth * 370 / 910);
      }
      const rows = curve.runs.map(run => [
        textValue(run.generator_dbm, 1), textValue(run.signal_dbfs, 1),
        Number.isFinite(curve.gain) && Number.isFinite(run.signal_dbfs) ? textValue(run.signal_dbfs - run.generator_dbm - curve.gain, 1) : noValue,
        toneState(run),
      ]);
      const columns = [column('Eingang dBm', 36), column('Träger dBFS', 35, 'right'),
        column('Abweichung dB', 39, 'right'), column('Status', 68)];
      table(doc, columns, rows.slice(0, 29), margin, 118, 5);
      for (let index = 29; index < rows.length; index += 45) {
        doc.addPage();
        title(doc, profileText(curve.profile), margin, 28, 14);
        table(doc, columns, rows.slice(index, index + 45), margin, 38, 5);
      }
      await new Promise(resolve => setTimeout(resolve, 0));
    }
  }

  const response = responseCurves(jobs);
  if (response.length) {
    page('Frequenzgang', 'Generator 14,000 MHz bei -80 dBm. SUB wurde von 13,040 bis 14,960 MHz in 10-kHz-Schritten abgestimmt.');
    if (response.some(curve => curve.points.length)) {
      drawGeneratorChart(canvas, responseSeries(response, true), {xLabel: translate('Träger relativ zu SUB (kHz)'),
        yLabel: translate('Relativpegel (dB)'), xRange: [-960, 960], paper: true});
      doc.addImage(canvas.toDataURL('image/jpeg', 0.88), 'JPEG', margin, 52, contentWidth, contentWidth * 370 / 910);
    }
    body(doc, translate('DIGI-SEL Aus durchgezogen · Ein gestrichelt · Pfeil zeigt obere Pegelgrenze'), margin, 131, 8.5);
    table(doc, [column('DIGI-SEL', 22), column('Messpunkte', 26, 'right'), column('Referenz dBFS', 34, 'right'),
      column('-3 dB kHz', 30, 'right'), column('Welligkeit dB', 31, 'right'), column('Asymmetrie dB', 35, 'right')], response.map(curve => [
      translate(curve.job.digiSel ? 'Ein' : 'Aus'), String(curve.runs.length), textValue(curve.reference, 1), textValue(curve.bandwidth, 1),
      textValue(curve.ripple, 2), textValue(curve.symmetry, 2),
    ]), margin, 138, 6);
    paragraph(doc, translate('DC und Nyquist liegen in Messlücken. Welligkeit und Asymmetrie beziehen sich auf ±500 kHz. Die Kurve enthält den Einfluss der analogen HF-Filter.'), margin, 165);
    paragraph(doc, translate('Die Normierung verwendet den Median der gemessenen Trägerpegel in den zentralen ±50 kHz.'), margin, 179);
  }

  const image = jobs.find(job => job.mode === 'image');
  if (image?.runs.length) {
    page('Spiegelfrequenzunterdrückung', 'SUB 14,000 MHz · Generator 14,200 MHz bei -60 dBm. Der Spiegel wird am negativen Offset des gemessenen Nutzträgers ausgewertet.');
    table(doc, [column('Profil', 61), column('Nutzträger dBFS', 28, 'right'), column('Spiegel dBFS', 28, 'right'),
      column('IRR', 24, 'right'), column('Status', 37)], image.runs.map(run => [
      profileText(run), textValue(run.signal_dbfs, 1),
      Number.isFinite(run.mirror_limit_dbfs) ? `< ${textValue(run.mirror_limit_dbfs, 1)}` : textValue(run.mirror_dbfs, 1),
      imageText(run), Number.isFinite(run.signal_dbfs) && !run.clip_count ? noValue : toneState(run),
    ]), margin, 55, 6, 8);
    paragraph(doc, translate('Ein größer-als-Zeichen kennzeichnet eine Untergrenze der IRR. Die Messgrenze liegt 12 dB über dem lokalen FFT-Rauschboden am Spiegeloffset.'), margin,
      55 + 6 * (image.runs.length + 1) + 10);
  }

  const interruptions = jobs.filter(job => job.error);
  if (interruptions.length) {
    for (let index = 0; index < interruptions.length; index += 15) {
      page('Unvollständige Generator-Messungen', 'Die erfassten Werte stehen in den jeweiligen Abschnitten.');
      interruptions.slice(index, index + 15).forEach((job, slot) => {
        paragraph(doc, translate(job.error), margin, 55 + 12 * slot);
      });
    }
  }
}

export async function buildRxReport({records, frequencies, started, finished, error, generatorJobs = []}) {
  const JsPdf = await loadPdfLibrary();
  const doc = new JsPdf({format: 'a4', unit: 'mm', compress: true, putOnlyUsedFonts: true});
  doc.setProperties({title: translate('RX-Messbericht'), subject: 'IC-7610 / kmcontrol', creator: 'kmcontrol'});
  const groups = groupFrequencies(frequencies, records);
  summaryPage(doc, groups, records, started, finished, error);
  frequencyTables(doc, groups);

  const canvas = document.createElement('canvas');
  canvas.width = 640;
  canvas.height = 400;
  const measured = records.filter(run => run.result);
  for (let index = 0; index < measured.length;) {
    doc.addPage();
    const run = measured[index++];
    detailBlock(doc, run, 24, canvas);
    if (run.correction || (measured[index] && !measured[index].correction)) {
      doc.setDrawColor('#bdd1d9');
      doc.line(margin, 147, pageWidth - margin, 147);
      if (run.correction) {
        correctedBlock(doc, run, 154, canvas);
      } else {
        detailBlock(doc, measured[index++], 154, canvas);
      }
    }
    await new Promise(resolve => setTimeout(resolve, 0));
  }

  if (generatorJobs.length) await generatorPages(doc, canvas, records, generatorJobs);

  const pages = doc.getNumberOfPages();
  for (let page = 1; page <= pages; ++page) {
    doc.setPage(page);
    doc.setFillColor('#006f8a');
    doc.rect(margin, 12, 14, 1.3, 'F');
    body(doc, 'kmcontrol  /  IC-7610', margin + 18, 13.2, 8);
    doc.setDrawColor('#bdd1d9');
    doc.line(margin, 281, pageWidth - margin, 281);
    body(doc, translate('RX-Messbericht'), margin, 287, 8);
    doc.text(`${page} / ${pages}`, pageWidth - margin, 287, {align: 'right'});
  }
  return doc.output('blob');
}
