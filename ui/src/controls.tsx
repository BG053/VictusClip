import { HugeiconsIcon, type IconSvgElement } from '@hugeicons/react'
import { ArrowRight01Icon } from '@hugeicons/core-free-icons'
import type { ReactNode } from 'react'

export function Row({ icon, title, sub, onClick, state, on, end }: { icon: IconSvgElement; title: string; sub?: string; onClick: () => void; state?: string; on?: boolean; end?: IconSvgElement | null }) {
  return (
    <button type="button" onClick={onClick} className="flex w-full items-center gap-3 rounded-xl px-3 py-2 text-left transition-colors hover:bg-white/10 active:bg-white/15">
      <HugeiconsIcon icon={icon} size={20} className={on ? 'text-lime' : 'text-white'} />
      <span className="min-w-0 flex-1">
        <span className="block text-[14.5px] font-semibold">{title}</span>
        {sub && <span className="block truncate text-[12.5px] text-sub tabular-nums">{sub}</span>}
      </span>
      {state && <span className={`text-[13px] font-semibold ${on ? 'text-lime' : 'text-sub'}`}>{state}</span>}
      {end !== null && <HugeiconsIcon icon={end ?? ArrowRight01Icon} size={18} className="text-white/70" />}
    </button>
  )
}

export function Toggle({ label, sub, on, onClick }: { label: string; sub?: string; on: boolean; onClick: () => void }) {
  return (
    <button type="button" role="switch" aria-checked={on} onClick={onClick} className="flex w-full items-center gap-3 text-left">
      <span className="flex-1">
        <span className="block text-sm">{label}</span>
        {sub && <span className="block text-[12.5px] text-sub">{sub}</span>}
      </span>
      <span className={`relative h-[22px] w-10 shrink-0 rounded-full transition-colors ${on ? 'bg-lime' : 'bg-white/20'}`}>
        <span className={`absolute top-[3px] left-[3px] size-4 rounded-full transition-transform ${on ? 'translate-x-[18px] bg-panel' : 'bg-white'}`} />
      </span>
    </button>
  )
}

export function Seg({ label, options, value, onPick, disabled }: { label?: string; options: string[]; value: number; onPick: (i: number) => void; disabled?: boolean }) {
  return (
    <fieldset disabled={disabled} className="min-w-0 disabled:opacity-45">
      {label && <legend className="mb-1.5 text-[12.5px] text-sub">{label}</legend>}
      <div className="flex rounded-xl bg-white/10 p-1">
        {options.map((o, i) => (
          <button key={o} type="button" aria-pressed={i === value} onClick={() => onPick(i)} className={`h-8 flex-1 rounded-lg text-[13px] transition-colors ${i === value ? 'bg-lime font-semibold text-panel' : 'hover:bg-white/10'}`}>{o}</button>
        ))}
      </div>
    </fieldset>
  )
}

export function Slider({ label, value, min = 0, max, step = 1, onChange, track, disabled }: { label: string; value: number; min?: number; max: number; step?: number; onChange: (v: number) => void; track?: string; disabled?: boolean }) {
  const p = ((value - min) / (max - min)) * 100
  return (
    <label className={`block ${disabled ? 'opacity-45' : ''}`}>
      <span className="flex justify-between text-[13px]"><span className="text-sub">{label}</span><span className="tabular-nums">{value}%</span></span>
      <input type="range" min={min} max={max} step={step} value={value} disabled={disabled} onChange={(e) => onChange(+e.target.value)} style={{ '--track': track ?? `linear-gradient(90deg, #86cc1e ${p}%, #ffffff2e ${p}%)` } as React.CSSProperties} />
    </label>
  )
}

export const Button = ({ children, onClick, main, disabled }: { children: ReactNode; onClick: () => void; main?: boolean; disabled?: boolean }) => (
  <button type="button" onClick={onClick} disabled={disabled} className={`h-11 w-full shrink-0 truncate rounded-xl px-4 text-sm font-semibold transition-colors disabled:opacity-45 ${main ? 'bg-lime text-panel hover:bg-[#97dd2e]' : 'bg-white/10 hover:bg-white/20'}`}>{children}</button>
)
export const Note = ({ children, tone }: { children: ReactNode; tone?: 'warn' | 'bad' | 'good' }) => <p className={`text-[12.5px] leading-relaxed ${tone === 'warn' ? 'text-amber-300' : tone === 'bad' ? 'text-red-400' : tone === 'good' ? 'text-lime' : 'text-sub'}`}>{children}</p>
export const Line = () => <hr className="my-2 border-white/15" />
