import { useEffect, useState } from 'react'

// Ponte com o VictusClip.exe: ele manda o estado em JSON e recebe "ACAO valor".
export type State = {
  replayOn: number; running: boolean; buffered: number; replaySec: number; lenIdx: number; clipLen: string
  recording: boolean; recSec: number; status: string; warn: string
  sys: number; mic: number; sysVol: number; micVol: number
  sat: number; satOk: boolean
  osd: number; osdPos: number; osdLevel: number; osdGraph: number; osdCores: number; osdClip: number; osdScale: number; osdContrast: number; osdAlpha: number
  fpsDenied: boolean; fpsAsked: boolean
  drv: { installed: string; latest: string; line: string; newer: boolean; busy: boolean; installing: boolean; checking: boolean; pm: number }
  clean: number; only: number; auto: number; studio: number
  rateIdx: number; fpsIdx: number; monitors: number; monitor: number
  keys: { name: string; key: string; busy: boolean }[]; capture: number
  autostart: boolean; dot: number; indPos: number; folder: string
}
type Msg = { state?: State; thumbs?: (string | null)[]; clip?: boolean }
type Host = { postMessage(m: string): void; addEventListener(t: 'message', f: (e: { data: Msg }) => void): void; removeEventListener(t: 'message', f: (e: { data: Msg }) => void): void }

const host = (window as unknown as { chrome?: { webview?: Host } }).chrome?.webview

export const act = (id: string, v = 0) => host?.postMessage(`${id} ${Math.round(v)}`)
export const sendKey = (vk: number, mods: number) => host?.postMessage(`KEY ${vk} ${mods}`)

/** Pede o clipe e so' termina quando o arquivo foi mesmo gravado. */
export const saveClip = () =>
  new Promise<void>((ok, fail) => {
    if (!host) return fail(new Error('sem app'))
    const end = (f: () => void) => { clearTimeout(t); host.removeEventListener('message', on); f() }
    const on = (e: { data: Msg }) => { if (e.data.clip !== undefined) end(e.data.clip ? ok : () => fail(new Error('clipe'))) }
    const t = setTimeout(() => end(() => fail(new Error('tempo'))), 30000)
    host.addEventListener('message', on)
    act('SAVE')
  })

export function useHost() {
  const [state, setState] = useState<State | null>(null)
  const [thumbs, setThumbs] = useState<(string | null)[]>([])
  useEffect(() => {
    const on = (e: { data: Msg }) => { if (e.data.state) setState(e.data.state); if (e.data.thumbs) setThumbs(e.data.thumbs) }
    host?.addEventListener('message', on)
    act('READY')
    return () => host?.removeEventListener('message', on)
  }, [])
  return { state, thumbs }
}
