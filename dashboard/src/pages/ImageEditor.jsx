// "Edit image": turn, flip, crop to a shape, brightness / contrast / saturation, then save as the
// image's next version (PUT /images/:id?ifVersion=<the version you opened>). The id, URLs, folder,
// tags and access stay; the old version stays in Versions. If someone saved another version while
// you were editing, the server says 409 and nothing is overwritten.
import { useEffect, useMemo, useRef, useState } from 'react';
import { FlipHorizontal2, FlipVertical2, RotateCcw, RotateCw, Undo2 } from 'lucide-react';
import { upload } from '../api.js';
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

export default function ImageEditorDialog({ image: live, source: liveSource, onClose, onSaved }) {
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
  const changed = JSON.stringify(e) !== JSON.stringify(START);

  useEffect(() => {
    let off = false;
    let got = null;
    fetch(source, { credentials: 'same-origin', cache: 'no-store' })
      .then((r) => {
        if (!r.ok) throw new Error(`Could not open the image (${r.status})`);
        return r.blob();
      })
      .then((b) => createImageBitmap(b, { imageOrientation: 'from-image' }))
      .then((b) => {
        got = b;
        if (off) b.close();
        else setBmp(b);
      })
      .catch((err) => !off && setError(err.message));
    return () => {
      off = true;
      if (got) got.close();
    };
  }, [source]);

  // the preview: the same drawing, smaller
  useEffect(() => {
    if (!bmp || !canvasRef.current) return;
    const id = requestAnimationFrame(() => {
      const longest = Math.max(bmp.width, bmp.height);
      const small = render(bmp, e, Math.min(1, 900 / longest));
      const c = canvasRef.current;
      if (!c) return;
      c.width = small.width;
      c.height = small.height;
      c.getContext('2d').drawImage(small, 0, 0);
    });
    return () => cancelAnimationFrame(id);
  }, [bmp, e]);

  const turned = bmp && e.rot % 180 !== 0;
  const size = useMemo(() => {
    if (!bmp) return null;
    const b = cropBox(turned ? bmp.height : bmp.width, turned ? bmp.width : bmp.height, e.aspect, e.posX, e.posY);
    return `${b.w} × ${b.h}`;
  }, [bmp, turned, e.aspect, e.posX, e.posY]);
  const canMoveX = bmp && e.aspect !== 'free' && size && Number(size.split(' × ')[0]) < (turned ? bmp.height : bmp.width);
  const canMoveY = bmp && e.aspect !== 'free' && size && Number(size.split(' × ')[1]) < (turned ? bmp.width : bmp.height);

  const save = async () => {
    setError('');
    setProgress(0);
    try {
      const [type, ext] = OUT[image.format] || OUT.png;
      const full = render(bmp, e, 1);
      const blob = await new Promise((res, rej) => full.toBlob((b) => (b ? res(b) : rej(new Error('Could not encode the image'))), type, 0.92));
      const f = new FormData();
      const base = (image.originalName || image.id).replace(/\.[a-z0-9]+$/i, '');
      f.append('file', blob, `${base}.${ext}`);
      const r = await upload(`/images/${encodeURIComponent(image.id)}?ifVersion=${image.version}`, f, setProgress, 'PUT');
      onSaved(r);
    } catch (err) {
      if (err.status === 409) setConflict(true);
      setError(err.message);
      setProgress(null);
    }
  };

  const busy = progress !== null;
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
          <Button kind="primary" busy={busy} disabled={!bmp || !changed || conflict || newer} onClick={save}>
            {busy ? `Saving ${Math.round(progress * 100)}%` : 'Save as new version'}
          </Button>
        </>
      }
    >
      <div className="editor">
        <div className="editor-stage checker">
          {!bmp && !error && <Spinner />}
          {bmp && <canvas ref={canvasRef} aria-label="Preview of the edit" data-testid="editor-canvas" />}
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
        {bmp && (
          <div className="editor-tools">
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
              <Button small icon={Undo2} disabled={!changed} onClick={() => setE(START)}>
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
