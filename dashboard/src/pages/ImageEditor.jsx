// "Edit image": turn, flip, crop to a shape, brightness / contrast / saturation, then save as the
// image's next version (PUT /images/:id?ifVersion=<the version you opened>). The id, URLs, folder,
// tags and access stay; the old version stays in Versions. If someone saved another version while
// you were editing, the server says 409 and nothing is overwritten.
//
// AI (Stage 10d, on the server's CPU): auto enhance, remove the background, paint over an object to
// remove it. They run first, on the uncut picture, in the order chosen (POST /images/:id/ai-edit);
// turning / cropping / sliders apply on top. Previews are made smaller; Save fetches the full size.
import { useEffect, useMemo, useRef, useState } from 'react';
import { Brush, Eraser, FlipHorizontal2, FlipVertical2, RotateCcw, RotateCw, Sparkles, Undo2, X } from 'lucide-react';
import { postForBlob, upload } from '../api.js';
import { Button, Modal, Spinner } from '../ui.jsx';

const ASPECTS = [
  ['free', 'Original'],
  ['1:1', 'Square'],
  ['4:3', '4:3'],
  ['3:4', '3:4'],
  ['16:9', '16:9'],
  ['9:16', '9:16'],
];
const START = { rot: 0, flipH: false, flipV: false, aspect: 'free', posX: 50, posY: 50, brightness: 0, contrast: 0, saturation: 0 };

// the part of the turned picture that is kept: the biggest rectangle of that shape, moved by posX / posY (0-100)
export function cropBox(w, h, aspect, posX, posY) {
  if (aspect === 'free') return { x: 0, y: 0, w, h };
  const [a, b] = aspect.split(':').map(Number);
  let cw = w,
    ch = Math.round((w * b) / a);
  if (ch > h) {
    ch = h;
    cw = Math.round((h * a) / b);
  }
  return { x: Math.round(((w - cw) * posX) / 100), y: Math.round(((h - ch) * posY) / 100), w: cw, h: ch };
}

// brightness / contrast / saturation, -100..100 each, on the pixels (the same on every browser)
export function adjust(data, { brightness, contrast, saturation }) {
  if (!brightness && !contrast && !saturation) return;
  const br = (brightness / 100) * 255;
  const c = contrast / 100;
  const cf = c >= 0 ? 1 / Math.max(1 - c, 0.01) : 1 + c; // 0 -> 1, +100 -> very strong, -100 -> flat grey
  const s = 1 + saturation / 100;
  const lut = new Uint8ClampedArray(256);
  for (let i = 0; i < 256; i++) lut[i] = Math.round((i + br - 128) * cf + 128);
  for (let i = 0; i < data.length; i += 4) {
    let r = lut[data[i]],
      g = lut[data[i + 1]],
      b = lut[data[i + 2]];
    if (s !== 1) {
      const l = 0.299 * r + 0.587 * g + 0.114 * b;
      r = l + (r - l) * s;
      g = l + (g - l) * s;
      b = l + (b - l) * s;
    }
    data[i] = r;
    data[i + 1] = g;
    data[i + 2] = b;
  }
}

// draw the edit of `bmp` at `scale` (1 = full size) into a new canvas
function render(bmp, e, scale) {
  const turned = e.rot % 180 !== 0;
  const tw = turned ? bmp.height : bmp.width;
  const th = turned ? bmp.width : bmp.height;
  const box = cropBox(tw, th, e.aspect, e.posX, e.posY);
  const ow = Math.max(1, Math.round(box.w * scale));
  const oh = Math.max(1, Math.round(box.h * scale));
  const canvas = document.createElement('canvas');
  canvas.width = ow;
  canvas.height = oh;
  const g = canvas.getContext('2d');
  g.imageSmoothingQuality = 'high';
  g.scale(scale, scale);
  g.translate(-box.x, -box.y);
  // turn + flip around the centre of the turned picture
  g.translate(tw / 2, th / 2);
  g.rotate((e.rot * Math.PI) / 180);
  g.scale(e.flipH ? -1 : 1, e.flipV ? -1 : 1);
  g.drawImage(bmp, -bmp.width / 2, -bmp.height / 2);
  if (e.brightness || e.contrast || e.saturation) {
    const px = g.getImageData(0, 0, ow, oh);
    adjust(px.data, e);
    g.setTransform(1, 0, 0, 1, 0, 0);
    g.putImageData(px, 0, 0);
  }
  return canvas;
}

const OUT = { jpeg: ['image/jpeg', 'jpg'], jpg: ['image/jpeg', 'jpg'], png: ['image/png', 'png'], webp: ['image/webp', 'webp'] };
const PREVIEW_SIDE = 1600;

// what an AI step is called in the list
export function stepLabel(s) {
  if (s.improve) return 'Auto enhance';
  if (s.backgroundRemoval) return 'Background removed';
  if (s.removeObject) return 'Object removed';
  return '?';
}

// the painted strokes as a black / white PNG (white = remove), at most 800 px
function maskDataUrl(strokes, w, h) {
  const s = Math.min(1, 800 / Math.max(w, h));
  const c = document.createElement('canvas');
  c.width = Math.max(1, Math.round(w * s));
  c.height = Math.max(1, Math.round(h * s));
  const g = c.getContext('2d');
  g.fillStyle = '#000';
  g.fillRect(0, 0, c.width, c.height);
  g.fillStyle = '#fff';
  for (const p of strokes) {
    g.beginPath();
    g.arc(p.x * c.width, p.y * c.height, p.r * c.width, 0, Math.PI * 2);
    g.fill();
  }
  return c.toDataURL('image/png');
}

async function bitmapOf(blob) {
  return createImageBitmap(blob, { imageOrientation: 'from-image' });
}

export default function ImageEditorDialog({ image: live, source: liveSource, ai = {}, onClose, onSaved }) {
  // what was opened stays what is edited and saved over, even when the page refreshes underneath
  // (live events): a newer version then makes the save fail with 409 instead of overwriting it
  const [image] = useState(live);
  const [source] = useState(liveSource);
  const newer = live.version !== image.version;
  const [bmp, setBmp] = useState(null);
  const [error, setError] = useState('');
  const [e, setE] = useState(START);
  const [progress, setProgress] = useState(null);
  const [conflict, setConflict] = useState(false);
  const canvasRef = useRef(null);
  const set = (k, v) => setE((x) => ({ ...x, [k]: v }));
  // AI: the opened picture, the steps, the picture after them (a preview size), the brush
  const [orig, setOrig] = useState(null);
  const [steps, setSteps] = useState([]);
  const [aiBusy, setAiBusy] = useState(false);
  const [brush, setBrush] = useState(null); // null, or {size, strokes: [{x, y, r}]} (fractions)
  const changed = JSON.stringify(e) !== JSON.stringify(START) || steps.length > 0;
  const transparent = steps.some((x) => x.backgroundRemoval);
  const hasStep = (k) => steps.some((x) => x[k]);

  useEffect(() => {
    let off = false;
    let got = null;
    fetch(source, { credentials: 'same-origin', cache: 'no-store' })
      .then((r) => {
        if (!r.ok) throw new Error(`Could not open the image (${r.status})`);
        return r.blob();
      })
      .then((b) => bitmapOf(b))
      .then((b) => {
        got = b;
        if (off) b.close();
        else {
          setOrig(b);
          setBmp(b);
        }
      })
      .catch((err) => !off && setError(err.message));
    return () => {
      off = true;
      if (got) got.close();
    };
  }, [source]);

  // AI steps changed: the picture after them, from the server (smaller, for the preview)
  const aiBmp = useRef(null); // the last AI result shown (closed when the next one replaces it)
  const showAi = (b) => {
    const old = aiBmp.current;
    aiBmp.current = b;
    setBmp(b || orig);
    if (old && old !== b) setTimeout(() => old.close(), 0);
  };
  useEffect(() => () => aiBmp.current && aiBmp.current.close(), []);
  useEffect(() => {
    if (!orig) return;
    if (!steps.length) {
      showAi(null);
      return;
    }
    const ctl = new AbortController();
    setAiBusy(true);
    setError('');
    postForBlob(`/images/${encodeURIComponent(image.id)}/ai-edit`, { steps, maxSide: PREVIEW_SIDE }, ctl.signal)
      .then(({ blob }) => bitmapOf(blob))
      .then((b) => {
        if (ctl.signal.aborted) b.close();
        else showAi(b);
      })
      .catch((err) => {
        if (err.name === 'AbortError') return;
        setError(err.message);
        setSteps((x) => x.slice(0, -1)); // the step that failed goes away again
      })
      .finally(() => !ctl.signal.aborted && setAiBusy(false));
    return () => ctl.abort();
  }, [orig, steps, image.id]);

  const toggleStep = (k, value) => setSteps((x) => (x.some((s) => s[k]) ? x.filter((s) => !s[k]) : [...x, { [k]: value }]));

  // the preview: the same drawing, smaller
  useEffect(() => {
    if (!bmp || !canvasRef.current) return;
    const id = requestAnimationFrame(() => {
      const longest = Math.max(bmp.width, bmp.height);
      // painting: the picture as the AI sees it (not turned or cut), with the strokes in red
      const small = render(bmp, brush ? START : e, Math.min(1, 900 / longest));
      const c = canvasRef.current;
      if (!c) return;
      c.width = small.width;
      c.height = small.height;
      const g = c.getContext('2d');
      g.drawImage(small, 0, 0);
      if (brush) {
        g.fillStyle = 'rgba(239, 68, 68, 0.55)';
        for (const p of brush.strokes) {
          g.beginPath();
          g.arc(p.x * c.width, p.y * c.height, p.r * c.width, 0, Math.PI * 2);
          g.fill();
        }
      }
    });
    return () => cancelAnimationFrame(id);
  }, [bmp, e, brush]);

  const paint = (ev) => {
    if (!brush || !canvasRef.current) return;
    if (ev.type === 'pointermove' && !ev.buttons && ev.pointerType === 'mouse') return;
    const r = canvasRef.current.getBoundingClientRect();
    const x = (ev.clientX - r.left) / r.width;
    const y = (ev.clientY - r.top) / r.height;
    if (x < 0 || y < 0 || x > 1 || y > 1) return;
    ev.preventDefault();
    setBrush((b) => b && { ...b, strokes: [...b.strokes, { x, y, r: b.size / 200 }] });
  };
  const removePainted = () => {
    const w = (orig || bmp).width,
      h = (orig || bmp).height;
    setSteps((x) => [...x, { removeObject: { mask: maskDataUrl(brush.strokes, w, h) } }]);
    setBrush(null);
  };

  // sizes are the full picture's (the AI preview may be smaller)
  const full = orig || bmp;
  const turned = full && e.rot % 180 !== 0;
  const size = useMemo(() => {
    if (!full) return null;
    const b = cropBox(turned ? full.height : full.width, turned ? full.width : full.height, e.aspect, e.posX, e.posY);
    return `${b.w} × ${b.h}`;
  }, [full, turned, e.aspect, e.posX, e.posY]);
  const canMoveX = full && e.aspect !== 'free' && size && Number(size.split(' × ')[0]) < (turned ? full.height : full.width);
  const canMoveY = full && e.aspect !== 'free' && size && Number(size.split(' × ')[1]) < (turned ? full.width : full.height);

  const save = async () => {
    setError('');
    setProgress(0);
    try {
      const [type, ext] = transparent ? OUT.png : OUT[image.format] || OUT.png;
      let base = orig;
      if (steps.length) {
        const r = await postForBlob(`/images/${encodeURIComponent(image.id)}/ai-edit`, { steps });
        base = await bitmapOf(r.blob);
      }
      const full = render(base, e, 1);
      if (base !== orig) base.close();
      const blob = await new Promise((res, rej) => full.toBlob((b) => (b ? res(b) : rej(new Error('Could not encode the image'))), type, 0.92));
      const f = new FormData();
      const name = (image.originalName || image.id).replace(/\.[a-z0-9]+$/i, '');
      f.append('file', blob, `${name}.${ext}`);
      const r = await upload(`/images/${encodeURIComponent(image.id)}?ifVersion=${image.version}`, f, setProgress, 'PUT');
      onSaved(r);
    } catch (err) {
      if (err.status === 409) setConflict(true);
      setError(err.message);
      setProgress(null);
    }
  };

  const busy = progress !== null;
  const anyAi = ai.enhance || ai.backgroundRemoval || ai.objectRemoval;
  return (
    <Modal
      wide
      title={`Edit image (version ${image.version})`}
      onClose={busy ? () => {} : onClose}
      footer={
        <>
          <Button onClick={onClose} disabled={busy}>
            Cancel
          </Button>
          <Button kind="primary" busy={busy} disabled={!bmp || !changed || conflict || newer || aiBusy || !!brush} onClick={save}>
            {busy ? `Saving ${Math.round(progress * 100)}%` : 'Save as new version'}
          </Button>
        </>
      }
    >
      <div className="editor">
        <div className={'editor-stage checker' + (brush ? ' painting' : '')}>
          {!bmp && !error && <Spinner />}
          {bmp && (
            <canvas
              ref={canvasRef}
              aria-label={brush ? 'Paint over what to remove' : 'Preview of the edit'}
              data-testid="editor-canvas"
              onPointerDown={paint}
              onPointerMove={paint}
            />
          )}
          {aiBusy && (
            <div className="editor-busy" role="status">
              <Spinner label="AI is working…" />
            </div>
          )}
        </div>
        {newer && !error && (
          <p className="field-error" role="alert">
            Someone saved version {live.version} while you were editing. Saving now would be refused; close this and open the image
            again to edit the latest one.
          </p>
        )}
        {error && (
          <p className="field-error" role="alert">
            {conflict ? 'Someone saved a newer version while you were editing. Close this and open the image again; nothing was overwritten.' : error}
          </p>
        )}
        {bmp && brush && (
          <div className="editor-tools" data-testid="editor-brush">
            <p>
              <strong>Paint over what should go</strong> <span className="muted small">(finger or mouse)</span>
            </p>
            <Slider label="Brush size" value={brush.size} min={1} max={15} onChange={(v) => setBrush((b) => ({ ...b, size: v }))} />
            <div className="row">
              <Button small icon={Undo2} disabled={!brush.strokes.length} onClick={() => setBrush((b) => ({ ...b, strokes: [] }))}>
                Clear
              </Button>
              <Button small icon={X} onClick={() => setBrush(null)}>
                Cancel
              </Button>
              <Button small kind="primary" icon={Eraser} disabled={!brush.strokes.length} onClick={removePainted}>
                Remove painted area
              </Button>
            </div>
            <p className="muted small">The server fills the painted area from the picture around it. Small objects work best.</p>
          </div>
        )}
        {bmp && !brush && (
          <div className="editor-tools">
            {anyAi && (
              <div className="field" data-testid="editor-ai">
                <span className="field-label">AI</span>
                <div className="row">
                  {ai.enhance && (
                    <Button small icon={Sparkles} aria-pressed={hasStep('improve')} disabled={aiBusy} onClick={() => toggleStep('improve', 70)}>
                      Auto enhance
                    </Button>
                  )}
                  {ai.backgroundRemoval && (
                    <Button
                      small
                      icon={Eraser}
                      aria-pressed={hasStep('backgroundRemoval')}
                      disabled={aiBusy}
                      onClick={() => toggleStep('backgroundRemoval', true)}
                    >
                      Remove background
                    </Button>
                  )}
                  {ai.objectRemoval && (
                    <Button small icon={Brush} disabled={aiBusy} onClick={() => setBrush({ size: 5, strokes: [] })}>
                      Remove object
                    </Button>
                  )}
                </div>
                {steps.length > 0 && (
                  <div className="row">
                    <span className="chips">
                      {steps.map((x, i) => (
                        <span key={i} className="chip">
                          {i + 1}. {stepLabel(x)}
                        </span>
                      ))}
                    </span>
                    <Button small icon={Undo2} disabled={aiBusy} onClick={() => setSteps((x) => x.slice(0, -1))}>
                      Undo AI
                    </Button>
                  </div>
                )}
                {transparent && <p className="muted small">Saved as PNG, to keep the transparent background.</p>}
              </div>
            )}
            <div className="row">
              <Button small icon={RotateCcw} onClick={() => set('rot', (e.rot + 270) % 360)}>
                Left
              </Button>
              <Button small icon={RotateCw} onClick={() => set('rot', (e.rot + 90) % 360)}>
                Right
              </Button>
              <Button small icon={FlipHorizontal2} aria-pressed={e.flipH} onClick={() => set('flipH', !e.flipH)}>
                Flip
              </Button>
              <Button small icon={FlipVertical2} aria-pressed={e.flipV} onClick={() => set('flipV', !e.flipV)}>
                Flip up
              </Button>
              <Button
                small
                icon={Undo2}
                disabled={!changed}
                onClick={() => {
                  setE(START);
                  setSteps([]);
                }}
              >
                Reset
              </Button>
            </div>
            <div className="field">
              <span className="field-label">
                Shape <span className="muted small">{size}</span>
              </span>
              <div className="seg" role="radiogroup" aria-label="Shape">
                {ASPECTS.map(([k, label]) => (
                  <button key={k} type="button" role="radio" aria-checked={e.aspect === k} className={e.aspect === k ? 'on' : ''} onClick={() => setE((x) => ({ ...x, aspect: k, posX: 50, posY: 50 }))}>
                    {label}
                  </button>
                ))}
              </div>
            </div>
            {canMoveX && <Slider label="Left ↔ right" value={e.posX} min={0} max={100} onChange={(v) => set('posX', v)} />}
            {canMoveY && <Slider label="Top ↕ bottom" value={e.posY} min={0} max={100} onChange={(v) => set('posY', v)} />}
            <Slider label="Brightness" value={e.brightness} min={-100} max={100} onChange={(v) => set('brightness', v)} />
            <Slider label="Contrast" value={e.contrast} min={-100} max={100} onChange={(v) => set('contrast', v)} />
            <Slider label="Saturation" value={e.saturation} min={-100} max={100} onChange={(v) => set('saturation', v)} />
            <p className="muted small">The current version stays in Versions; you can restore it any time.</p>
          </div>
        )}
      </div>
    </Modal>
  );
}

function Slider({ label, value, min, max, onChange }) {
  return (
    <label className="field slider">
      <span className="field-label">
        {label} <span className="muted small">{value > 0 && min < 0 ? '+' + value : value}</span>
      </span>
      <input type="range" min={min} max={max} value={value} onChange={(ev) => onChange(Number(ev.target.value))} onDoubleClick={() => onChange(min < 0 ? 0 : 50)} />
    </label>
  );
}
