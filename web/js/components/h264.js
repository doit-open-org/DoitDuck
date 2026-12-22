// The camera's H.264 live in a <video>, through jmuxer: smooth first, then close to live.
// jmuxer only packs the frames; the timeline and how far behind live it plays are kept here, as Safari shows
// frames late, starts late, and needs a second or more to seek.
const FRAME_MS = 1000 / 15;
const JUMP_S = 1.5; /* this far beyond the wanted delay (a page that slept): seek; otherwise only the rate changes */

// iPhones have ManagedMediaSource (iOS 17.1) and no MediaSource; jmuxer knows only the latter.
export const canPlay = () => !!(window.MediaSource || window.ManagedMediaSource);

function load() {
  if (window.JMuxer) return Promise.resolve();
  return new Promise((ok, fail) => {
    const s = document.createElement('script');
    s.src = 'vendor/jmuxer.min.js';
    s.onload = ok;
    s.onerror = fail;
    document.head.append(s);
  });
}

// The SPS with "no frame is shown out of order" added (bitstream_restriction, max_num_reorder_frames 0). The encoder
// leaves it out, and Apple's decoder then holds back up to 5 frames in case one is. Unchanged if it is there already.
export function lowDelay(sps) {
  const raw = [];
  for (let i = 0; i < sps.length; i++) {
    if (i > 1 && sps[i] === 3 && !sps[i - 1] && !sps[i - 2]) continue;
    raw.push(sps[i]);
  }
  if (![66, 77].includes(raw[1])) return sps; /* the High profiles have more fields before those read here */
  let bits = raw.map(b => b.toString(2).padStart(8, '0')).join(''), p = 32;
  bits = bits.slice(0, bits.lastIndexOf('1')); /* without the stop bit */
  const u = n => parseInt(bits.slice(p, p += n), 2);
  const ue = () => { let z = 0; while (bits[p] === '0') { p++; z++; } return u(z + 1) - 1; };
  ue(); ue();                                   /* id, frame_num bits */
  const poc = ue();
  if (poc === 0) ue();
  else if (poc === 1) return sps;
  const refs = ue();
  u(1); ue(); ue();                             /* gaps, width, height */
  if (!u(1)) u(1);                              /* frames only, else field mode */
  u(1);
  if (u(1)) { ue(); ue(); ue(); ue(); }         /* cropping */
  if (!u(1)) return sps;                        /* no VUI to add it to */
  if (u(1) && u(8) === 255) u(32);              /* aspect ratio */
  if (u(1)) u(1);                               /* overscan */
  if (u(1)) { u(4); if (u(1)) u(24); }          /* signal type, colours */
  if (u(1)) { ue(); ue(); }                     /* chroma position */
  if (u(1)) { u(32); u(32); u(1); }             /* timing */
  if (u(1) || u(1)) return sps;                 /* buffering models: not from this encoder */
  u(1);                                         /* picture structure */
  if (bits[p] !== '0') return sps;              /* restricted already */
  const code = v => { const b = (v + 1).toString(2); return '0'.repeat(b.length - 1) + b; };
  // Restricted: vectors past the edge, no size limits, vectors up to 2^16, none reordered, refs frames kept. Stop bit.
  bits = bits.slice(0, p) + '11' + code(0) + code(0) + code(16) + code(16) + code(0) + code(Math.max(refs, 1)) + '1';
  bits = bits.padEnd(Math.ceil(bits.length / 8) * 8, '0');
  const out = [];
  for (let i = 0; i < bits.length; i += 8) {
    const b = parseInt(bits.slice(i, i + 8), 2);
    if (b < 4 && out.length > 1 && !out.at(-1) && !out.at(-2)) out.push(3);
    out.push(b);
  }
  return Uint8Array.from(out);
}

// The frame with its SPS, if it has one (a key frame starts with it), made low delay.
function patch(frame) {
  const start = i => !frame[i] && !frame[i + 1] && frame[i + 2] === 1;
  for (let i = 0; i + 3 < Math.min(frame.length, 256); i++) {
    if (!start(i)) continue;
    if ((frame[i + 3] & 31) !== 7) continue;
    let end = i + 3;
    while (end + 2 < frame.length && !start(end)) end++;
    while (end > i + 3 && !frame[end - 1]) end--; /* the zeros before a start code are not the SPS's */
    const sps = lowDelay(frame.subarray(i + 3, end)), out = new Uint8Array(frame.length - (end - i - 3) + sps.length);
    out.set(frame.subarray(0, i + 3));
    out.set(sps, i + 3);
    out.set(frame.subarray(end), i + 3 + sps.length);
    return out;
  }
  return frame;
}

// Plays url's frames in video until stop(); onClose when the duck closes it. A promise of {stop}.
export async function play(video, url, onClose) {
  if (!window.MediaSource) window.MediaSource = window.ManagedMediaSource;
  video.disableRemotePlayback = true; /* ManagedMediaSource does not open without it */
  await load();
  // Its own catching up seeks to the very end every second, where there is nothing to play: never.
  const mux = new window.JMuxer({node: video, mode: 'video', fps: 15, flushingTime: 0, maxDelay: 1e9});
  const ws = new WebSocket(url);
  ws.binaryType = 'arraybuffer';
  let t0 = 0, last = 0, fed = 0, period = FRAME_MS, want = 0.2, rate = 1, seen = -1, stuck = 0;

  // Even frame times, however unevenly they arrive, that add up to the real time.
  function duration(now) {
    if (!last) t0 = now;
    else period += (Math.min(now - last, 200) - period) * 0.03;
    last = now;
    const late = now - t0 - fed;
    const ms = Math.round(Math.abs(late) > 1000 ? Math.max(late, 1) : Math.min(Math.max(period + late * 0.1, period / 2), period * 2));
    if (late < -1000) t0 = now - fed;
    fed += ms;
    return ms;
  }

  // Stays want seconds behind the newest frame, by playing a little faster or slower.
  function pace() {
    const b = video.buffered;
    if (!b.length) return;
    const end = b.end(b.length - 1), behind = end - video.currentTime;
    if (behind > want + JUMP_S && !video.seeking) {
      video.currentTime = end - want;
      return;
    }
    // Ran dry: more delay from now on, for a phone or a network that needs it.
    stuck = video.currentTime === seen && behind < 0.1 ? stuck + 1 : 0;
    seen = video.currentTime;
    if (stuck === 2) want = Math.min(want + 0.1, 0.6);
    const next = behind > want + 0.25 ? 1.1 : behind < want / 2 ? 0.9
      : (rate > 1 && behind > want) || (rate < 1 && behind < want) ? rate : 1;
    if (next !== rate) video.playbackRate = rate = next;
  }

  ws.onmessage = e => {
    mux.feed({video: patch(new Uint8Array(e.data)), duration: duration(performance.now())});
    pace();
  };
  ws.onclose = onClose;
  video.play().catch(() => {});
  return {stop() {
    ws.onclose = ws.onmessage = null;
    ws.close();
    mux.destroy();
    video.playbackRate = 1;
  }};
}
