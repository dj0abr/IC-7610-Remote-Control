const minTeeth = 4;
const receiverSpacing = 1365333.3333333333;

function uniqueLines(reference, antenna, tolerance) {
  const observations = reference.map(frequency => ({frequency, ref: frequency}))
    .concat(antenna.map(frequency => ({frequency, ant: frequency})))
    .filter(line => Number.isFinite(line.frequency))
    .sort((a, b) => a.frequency - b.frequency);
  const lines = [];
  let group;
  for (const line of observations) {
    if (!group || line.frequency - group.frequency > tolerance) {
      group = {...line};
      lines.push(group);
    } else {
      group.ref ??= line.ref;
      group.ant ??= line.ant;
    }
  }
  return lines;
}

function nearest(lines, frequency) {
  let low = 0;
  let high = lines.length;
  while (low < high) {
    const middle = (low + high) >>> 1;
    if (lines[middle].frequency < frequency) low = middle + 1;
    else high = middle;
  }
  if (low === 0) return lines[0];
  if (low === lines.length) return lines[low - 1];
  return frequency - lines[low - 1].frequency <= lines[low].frequency - frequency ? lines[low - 1] : lines[low];
}

function spacings(lines, binHz, tolerance) {
  const width = tolerance;
  const minimum = Math.ceil(4 * binHz / width);
  const extent = lines.at(-1).frequency - lines[0].frequency;
  const limit = Math.floor((extent / (minTeeth - 1) + tolerance) / width);
  if (limit < minimum) return [];
  const histogram = new Uint32Array(limit + 2);
  // On very dense scans distribute the anchors over the range. Every retained line is used for fitting.
  const stride = Math.max(1, Math.ceil(lines.length / 4096));
  for (let first = 0; first < lines.length - 1; first += stride) {
    const origin = lines[first].frequency;
    for (let second = first + 1; second < lines.length; second++) {
      const bucket = Math.round((lines[second].frequency - origin) / width);
      if (bucket > limit) break;
      if (bucket >= minimum) histogram[bucket]++;
    }
  }
  const peaks = [];
  for (let bucket = minimum; bucket <= limit; bucket++) {
    const count = histogram[bucket];
    if (!count || count < histogram[bucket - 1] || count <= histogram[bucket + 1]) continue;
    const votes = histogram[bucket - 1] + count + histogram[bucket + 1];
    const background = ((histogram[bucket - 5] ?? 0) + (histogram[bucket + 5] ?? 0)) * 1.5;
    const prominence = votes - background;
    if (votes >= 2 && prominence >= 2) peaks.push({spacing: bucket * width, prominence});
  }
  peaks.sort((a, b) => b.prominence - a.prominence || a.spacing - b.spacing);
  return peaks.slice(0, 32).map(peak => peak.spacing);
}

function regression() {
  let count = 0;
  let sumN = 0;
  let sumF = 0;
  let sumNN = 0;
  let sumNF = 0;
  return {
    add(index, frequency) {
      count++;
      sumN += index;
      sumF += frequency;
      sumNN += index * index;
      sumNF += index * frequency;
    },
    model() {
      const variance = sumNN - sumN * sumN / count;
      const covariance = sumNF - sumN * sumF / count;
      const spacing = covariance / variance;
      return {spacing, origin: (sumF - spacing * sumN) / count, variance, covariance,
        meanN: sumN / count, meanF: sumF / count};
    },
  };
}

function fitTrack(lines, low, high, seed, tolerance) {
  const fit = regression();
  const members = new Map([[0, low], [1, high]]);
  fit.add(0, 0);
  fit.add(1, high.frequency - low.frequency);
  for (const direction of [1, -1]) {
    let misses = 0;
    for (let index = direction > 0 ? 2 : -1; misses < 8; index += direction) {
      const {origin, spacing} = fit.model();
      const prediction = low.frequency + origin + spacing * index;
      if (Math.abs(spacing - seed) > 2 * tolerance ||
          prediction < lines[0].frequency - tolerance || prediction > lines.at(-1).frequency + tolerance) break;
      const line = nearest(lines, prediction);
      if (Math.abs(line.frequency - prediction) > tolerance) {
        misses++;
        continue;
      }
      members.set(index, line);
      fit.add(index, line.frequency - low.frequency);
      misses = 0;
    }
  }
  const model = fit.model();
  const indices = [...members.keys()].sort((a, b) => a - b);
  const count = indices.length;
  const span = indices.at(-1) - indices[0] + 1;
  const adjacent = indices.filter(index => members.has(index - 1)).length;
  if (count < minTeeth || adjacent < 2 || count / span < 0.45 || Math.abs(model.spacing - seed) > 2 * tolerance) return null;
  const origin = low.frequency + model.origin;
  const residuals = indices.map(index => members.get(index).frequency - origin - model.spacing * index);
  const rms = Math.sqrt(residuals.reduce((sum, error) => sum + error * error, 0) / count);
  if (rms > tolerance * 0.65 || residuals.some(error => Math.abs(error) > tolerance)) return null;
  return {...model, origin, meanF: model.meanF + low.frequency, rms, members, indices, first: members.get(indices[0]), last: members.get(indices.at(-1))};
}

function bestTrack(lines, seed, tolerance, total) {
  const anchors = [];
  for (const line of lines) {
    const next = nearest(lines, line.frequency + seed);
    if (Math.abs(next.frequency - line.frequency - seed) <= 1.6 * tolerance) anchors.push([line, next]);
  }
  const stride = Math.max(1, Math.ceil(anchors.length / 32));
  let best;
  for (let i = 0; i < anchors.length; i += stride) {
    const track = fitTrack(lines, ...anchors[i], seed, tolerance);
    if (!track) continue;
    const density = (total.length - 1) / (total.at(-1).frequency - total[0].frequency);
    const accidental = Math.min(0.9, 2 * tolerance * density);
    // Short, coincidentally regular runs become more likely as the spectrum fills up.
    if (total.length * (total.length - 1) / 2 * accidental ** (track.members.size - 2) > 0.15) continue;
    if (!best || track.members.size > best.members.size ||
        (track.members.size === best.members.size && track.rms < best.rms)) best = track;
  }
  return best;
}

function fitFamily(members, tolerance) {
  const tracks = members.map(lines => {
    const base = lines.values().next().value.frequency;
    const fit = regression();
    for (const [index, line] of lines) fit.add(index, line.frequency - base);
    const model = fit.model();
    return {...model, meanF: model.meanF + base, members: lines};
  });
  const variance = tracks.reduce((sum, track) => sum + track.variance, 0);
  const spacing = tracks.reduce((sum, track) => sum + track.covariance, 0) / variance;
  let errorPower = 0;
  let count = 0;
  for (const track of tracks) {
    track.origin = track.meanF - track.meanN * spacing;
    for (const [index, line] of track.members) {
      const error = line.frequency - (track.origin + index * spacing);
      if (Math.abs(error) > tolerance) return null;
      errorPower += error * error;
      count++;
    }
  }

  let separation;
  if (tracks.length === 2) {
    const difference = tracks[1].origin - tracks[0].origin;
    separation = Math.abs(difference - Math.round(difference / spacing) * spacing);
    if (separation < 2 * tolerance || separation > spacing / 4) return null;
  }
  return {tracks, spacing, separation, rms: Math.sqrt(errorPower / count)};
}

function combineTracks(track, second, tolerance) {
  if (!second || Math.abs(track.spacing - second.spacing) > tolerance) return null;
  const family = fitFamily([track.members, second.members], tolerance);
  if (!family) return null;
  const [first, other] = family.tracks;
  const shift = Math.round((other.origin - first.origin) / family.spacing);
  const overlap = second.indices.filter(index => track.members.has(index + shift)).length;
  return overlap >= 3 ? family : null;
}

function mergeParts(group, part, tolerance) {
  if (Math.abs(group.spacing - part.spacing) > tolerance) return null;
  const alignments = group.tracks.length === 2 || part.tracks.length === 2 ? [0, 1] : [0];
  for (const alignment of alignments) {
    const members = group.tracks.map(track => new Map(track.members));
    let compatible = true;
    for (const [index, track] of part.tracks.entries()) {
      const targetIndex = (index + alignment) % 2;
      const target = group.tracks[targetIndex];
      if (!target) {
        // A doublet supported in one part can continue as a single line elsewhere.
        members[targetIndex] = track.members;
        continue;
      }

      // Check the phase near the middle of the incoming part, where its fit is best constrained.
      const offset = (track.meanF - target.origin) / group.spacing - track.meanN;
      const shift = Math.round(offset);
      if (Math.abs(offset - shift) * group.spacing > tolerance) {
        compatible = false;
        break;
      }
      for (const [tooth, line] of track.members) {
        if (members[targetIndex].has(tooth + shift)) {
          compatible = false;
          break;
        }
        members[targetIndex].set(tooth + shift, line);
      }
      if (!compatible) break;
    }
    if (compatible) {
      const merged = fitFamily(members, tolerance);
      if (merged) return {...merged, sections: [...group.sections, ...part.sections]};
    }
  }
  return null;
}

function consolidate(parts, tolerance) {
  const groups = [];
  for (const part of parts) {
    let candidate = part;
    for (let index = 0; index < groups.length;) {
      const merged = mergeParts(groups[index], candidate, tolerance);
      if (merged) {
        candidate = merged;
        groups.splice(index, 1);
        index = 0;
      } else {
        index++;
      }
    }
    groups.push(candidate);
  }
  return groups;
}

function pattern(group, binHz) {
  const members = group.tracks.map(track =>
    [...track.members.values()].sort((a, b) => a.frequency - b.frequency));
  const tracks = members.map(lines => ({
    reference: lines.flatMap(line => line.ref === undefined ? [] : [line.ref]),
    antenna: lines.flatMap(line => line.ant === undefined ? [] : [line.ant]),
  }));
  const ref = tracks.reduce((count, row) => count + row.reference.length, 0);
  const ant = tracks.reduce((count, row) => count + row.antenna.length, 0);
  const sections = [];
  for (const section of group.sections.sort((a, b) => a.low - b.low)) {
    const previous = sections.at(-1);
    if (previous && section.low <= previous.high) previous.high = Math.max(previous.high, section.high);
    else sections.push({...section});
  }
  return {spacing: group.spacing, low: sections[0].low, high: sections.at(-1).high, sections,
    teeth: members.reduce((count, lines) => count + lines.length, 0), ref, ant, tracks,
    separation: group.separation, rms: group.rms,
    clock: ref >= 2 && Math.abs(group.spacing - receiverSpacing) <= 2 * binHz};
}

export function detectCombs({reference, antenna, binHz = 14.6484375}) {
  const tolerance = 0.6 * binHz;
  const lines = uniqueLines(reference, antenna, tolerance);
  const parts = [];
  let remaining = lines;
  while (remaining.length >= minTeeth) {
    let best;
    for (const seed of spacings(remaining, binHz, tolerance)) {
      const track = bestTrack(remaining, seed, tolerance, lines);
      if (!track) continue;
      if (!best || track.members.size > best.members.size ||
          (track.members.size === best.members.size && track.rms < best.rms)) best = track;
    }
    if (!best) break;
    const found = new Set(best.members.values());
    const rest = remaining.filter(line => !found.has(line));
    const second = bestTrack(rest, best.spacing, tolerance, lines);
    const doublet = combineTracks(best, second, tolerance);
    const models = doublet ? [best, second] : [best];
    const section = {low: Math.min(...models.map(model => model.first.frequency)),
      high: Math.max(...models.map(model => model.last.frequency))};
    const part = doublet ?? {tracks: [best], spacing: best.spacing, rms: best.rms};
    parts.push({...part, sections: [section]});
    if (doublet) for (const line of second.members.values()) found.add(line);
    remaining = doublet ? rest.filter(line => !found.has(line)) : rest;
  }
  const patterns = consolidate(parts, tolerance).map(group => pattern(group, binHz));
  return {patterns: patterns.sort((a, b) => a.spacing - b.spacing),
    lines: lines.length, reference: lines.filter(line => line.ref !== undefined).length,
    antenna: lines.filter(line => line.ant !== undefined).length, unmatched: remaining.length};
}

if (typeof WorkerGlobalScope !== 'undefined' && self instanceof WorkerGlobalScope) {
  self.onmessage = event => self.postMessage(detectCombs(event.data));
}
