import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const source = await readFile(new URL('../web/rx-combs.js', import.meta.url));
const {detectCombs} = await import('data:text/javascript;base64,' + source.toString('base64'));
const binHz = 1920000/131072;
const grid = (base, step, count, missing = []) => Array.from({length: count}, (_, i) =>
  base + step * i + 1.1 * Math.sin(i * 4.77)).filter((_, i) => !missing.includes(i));
const refClock = grid(1365333.333 * 9, 1365333.333, 10, [2, 7]);
const a = grid(27.5e6 + 123.4, 39998.88, 52, [2, 5, 6, 8, 24, 31]);
const b = grid(27.7e6 + 345.6, 61065, 26, [5, 7, 16]);
const b2 = grid(27.7e6 + 705.6, 61065, 26, [6, 11, 24]);
const c = grid(27.6e6 + 567.8, 63997, 21, [4, 15]);
const sprinkle = Array.from({length: 120}, (_, i) => 11e6 + 23e6 * ((Math.sin(i + .325) * 93171) % 1 + 1) % 23e6);
const result = detectCombs({reference: refClock.concat(a.slice(0, 10)),
  antenna: a.slice(7).concat(b, b2, c, sprinkle), binHz});
for (const spacing of [39998.88, 61065, 63997, 1365333.333]) {
  const match = result.patterns.find(p => Math.abs(p.spacing - spacing) < 1);
  assert.ok(match, 'Missing pattern ' + spacing);
  const referenceFrequencies = match.tracks.flatMap(track => track.reference);
  const antennaFrequencies = match.tracks.flatMap(track => track.antenna);
  assert.equal(referenceFrequencies.length, match.ref);
  assert.equal(antennaFrequencies.length, match.ant);
  if (spacing === 61065) {
    assert.ok(Math.abs(match.separation - 360) < 1.5, 'Missing doublet');
    assert.equal(match.tracks.length, 2);
    assert.ok(match.tracks.every(track => track.antenna.length === 23 && track.reference.length === 0));
  }
  if (spacing > 1e6) {
    assert.ok(match.clock && match.ant === 0 && match.ref === 8, 'Buried reference pattern');
    assert.deepEqual(referenceFrequencies, refClock);
  }
  if (spacing < 40000) assert.ok(match.ref >= 10 && match.ant > 24, 'Expected full scan and dedup');
}
assert.equal(result.patterns.length, 4);
assert.equal(detectCombs({reference: [], antenna: sprinkle, binHz}).patterns.length, 0);

const offsetReference = grid(28e6, 40e3, 10);
const offsetAntenna = offsetReference.map(frequency => frequency + 5);
const [offsetComb] = detectCombs({reference: offsetReference, antenna: offsetAntenna, binHz}).patterns;
assert.deepEqual(offsetComb.tracks, [{reference: offsetReference, antenna: offsetAntenna}]);

const sections = [
  grid(20_399_424, 39998.87, 59).concat(grid(20_400_353.14, 39998.87, 16)),
  grid(23_199_344, 39998.84, 5, [1]),
  grid(24_319_313, 39998.87, 99).concat(grid(24_360_241.91, 39998.87, 71)),
  grid(28_599_191, 39998.95, 6),
];
const sectionsAntenna = sections.flat();
const sectionsReference = sections[1].slice(0, 3).map(frequency => frequency - 3);
const grouped = detectCombs({antenna: sectionsAntenna, reference: sectionsReference, binHz});
assert.equal(grouped.patterns.length, 1);
assert.equal(grouped.unmatched, 0);
const [group] = grouped.patterns;
assert.ok(Math.abs(group.spacing - 39998.87) < 0.1);
assert.ok(Math.abs(group.separation - 930) < 1);
const observedSections = sections.map((lines, index) => index === 1 ? lines.concat(sectionsReference) : lines);
assert.deepEqual(group.sections, observedSections.map(lines => ({low: Math.min(...lines), high: Math.max(...lines)})));
assert.equal(group.ant, 255);
assert.equal(group.ref, 3);
assert.deepEqual(group.tracks.flatMap(track => track.antenna).sort((a, b) => a - b),
  sectionsAntenna.sort((a, b) => a - b));
assert.deepEqual(group.tracks.flatMap(track => track.reference), sectionsReference);

const phaseShifted = detectCombs({reference: grid(20e6, 40e3, 10),
  antenna: grid(24_000_100, 40e3, 10), binHz});
assert.equal(phaseShifted.patterns.length, 2);
assert.ok(phaseShifted.patterns.every(comb => comb.sections.length === 1 && comb.teeth === 10));
