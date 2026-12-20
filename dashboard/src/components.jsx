import { Link } from 'react-router-dom';
import { Check, EyeOff, FileImage, Film, Lock } from 'lucide-react';
import { Badge } from './ui.jsx';
import { bytes } from './util.js';

export const THUMB = 'w_320,h_320,c_fill,f_auto';

export function ModerationBadge({ status }) {
  if (!status || status === 'approved') return null;
  return <Badge tone={status === 'pending' ? 'warn' : 'danger'}>{status}</Badge>;
}

export function ImageThumb({ image, className = '' }) {
  const src = image.thumbnailUrl;
  return (
    <div className={'thumb checker ' + className}>
      {src ? (
        <img src={src} alt={(image.context && image.context.alt) || image.originalName || image.id} loading="lazy" decoding="async" />
      ) : image.placeholder ? (
        <img src={image.placeholder} alt="" style={{ filter: 'blur(6px)', transform: 'scale(1.15)' }} />
      ) : (
        <FileImage size={28} className="muted" aria-hidden="true" />
      )}
    </div>
  );
}

export function ImageTile({ image, selecting, selected, onToggle, to }) {
  const status = image.moderation && image.moderation.status;
  const inner = (
    <>
      <ImageThumb image={image} />
      <div className="tile-badges">
        {image.access === 'private' && (
          <Badge tone="accent" title="Private">
            <Lock size={11} /> private
          </Badge>
        )}
        <ModerationBadge status={status} />
        {image.animated && (
          <Badge title="Animated">
            <Film size={11} /> {image.pages}
          </Badge>
        )}
        {image.format === 'pdf' && <Badge>PDF {image.pages}p</Badge>}
      </div>
      {selecting && (
        <span className="tile-check" aria-hidden="true">
          {selected && <Check size={15} />}
        </span>
      )}
      <div className="tile-info">
        <span className="name">{image.id}</span>
        <span className="muted">
          {image.width}×{image.height} · {image.format} · {bytes(image.bytes)}
        </span>
      </div>
    </>
  );
  if (selecting)
    return (
      <button
        type="button"
        className={'tile' + (selected ? ' selected' : '')}
        style={{ font: 'inherit', textAlign: 'left', padding: 0, cursor: 'pointer' }}
        aria-pressed={selected}
        onClick={() => onToggle(image.id)}
      >
        {inner}
      </button>
    );
  return (
    <Link className="tile" to={to || '/images/' + encodeURIComponent(image.id)}>
      {inner}
    </Link>
  );
}

export function Hidden({ children }) {
  return (
    <span className="muted small row">
      <EyeOff size={14} aria-hidden="true" /> {children}
    </span>
  );
}
