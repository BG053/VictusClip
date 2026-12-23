import { HugeiconsIcon } from '@hugeicons/react'
import { ArrowLeft02Icon, Cancel01Icon, ChartHistogramIcon, ComputerIcon, Download04Icon, FloppyDiskIcon, Image02Icon, Mic01Icon, PlayIcon, RecordIcon, Settings02Icon, StopIcon, Time04Icon, VolumeHighIcon } from '@hugeicons/core-free-icons'
import { useEffect, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { GlassActionButton } from '@/components/liquid-glass/glass-action-button'
import { Button, Line, Note, Row, Seg, Slider, Toggle } from './controls'
import { act, saveClip, sendKey, useHost, type State } from './host'
import './index.css'

type Page = 'home' | 'replay' | 'audio' | 'osd' | 'screen' | 'driver' | 'config'
const TITLE: Record<Page, string> = { home: 'VictusClip', replay: 'Repetição instantânea', audio: 'Áudio', osd: 'Estatísticas', screen: 'Tela', driver: 'Driver', config: 'Configurações' }
const LEN = ['30 s', '1 min', '2,5 min', '5 min', '10 min']
const CORNERS = ['↖', '↗', '↙', '↘']
const clock = (s: number) => [s / 3600, (s / 60) % 60, s % 60].map((n) => String(Math.floor(n)).padStart(2, '0')).join(':')

function SaveClip({ s }: { s: State }) {
  return (
    <GlassActionButton size="lg" material="tinted" className="bg-[#86cc1e] text-[#0c0f0e]" icon={<HugeiconsIcon icon={FloppyDiskIcon} />} pendingLabel="Salvando" successLabel="Clipe salvo" errorLabel="Não salvou, tente de novo" resetAfter={2200} disabled={!s.replayOn || !s.running} onAction={saveClip}>
      {`Salvar últimos ${s.clipLen}`}
    </GlassActionButton>
  )
}

function Home({ s, thumbs, go }: { s: State; thumbs: (string | null)[]; go: (p: Page) => void }) {
  const k = (i: number, t: string) => (s.keys[i].key ? `${s.keys[i].key} - ${t}` : t)
  return (
    <>
      <Row icon={Image02Icon} title="Galeria" onClick={() => act('FOLDER')} />
      <div className="grid grid-cols-4 gap-2 px-3 pt-1 pb-3">
        {thumbs.map((t, i) => (
          <button key={i} type="button" aria-label={`Abrir clipe ${i + 1}`} onClick={() => act('THUMB', i)} className="aspect-[3/2] overflow-hidden rounded-lg bg-white/10 ring-white hover:ring-2">
            {t && <img src={t} alt="" className="size-full object-cover" />}
          </button>
        ))}
        {!thumbs.length && <p className="col-span-4 py-4 text-[12.5px] text-sub">Seus clipes aparecem aqui</p>}
      </div>
      <div className="relative isolate flex justify-center py-4"><SaveClip s={s} /></div>
      <Row icon={RecordIcon} on={s.recording} title={s.recording ? `Gravando ${clock(s.recSec)}` : 'Gravar'} sub={k(1, s.recording ? 'Parar' : 'Início')} onClick={() => act('REC')} end={s.recording ? StopIcon : PlayIcon} />
      <Row icon={Time04Icon} on={!!s.replayOn} title="Repetição instantânea" sub={k(2, 'ligar/desligar')} state={s.replayOn ? 'Ligada' : 'Desligada'} onClick={() => go('replay')} />
      <Line />
      <Row icon={Mic01Icon} on={!!s.mic} title="Microfone" sub={k(4, 'ligar/desligar')} state={s.mic ? 'Sempre ligado' : 'Desligado'} onClick={() => act('MIC')} end={null} />
      <Row icon={VolumeHighIcon} title="Áudio" sub={`Computador ${s.sys ? s.sysVol : 0}%, microfone ${s.mic ? s.micVol : 0}%`} onClick={() => go('audio')} />
      <Line />
      <Row icon={ChartHistogramIcon} on={!!s.osd} title="Estatísticas" sub={k(5, 'ligar/desligar')} state={s.osd ? 'Ligadas' : undefined} onClick={() => go('osd')} />
      <Row icon={ComputerIcon} title="Tela" sub={`Saturação em ${s.sat}%`} onClick={() => go('screen')} />
      <Row icon={Download04Icon} title="Driver" sub={s.drv.newer ? `Há um novo: ${s.drv.latest}` : `Versão ${s.drv.installed}`} onClick={() => go('driver')} />
      {(s.status || s.warn) && <div className="px-3 pt-3"><Note tone={s.status ? 'bad' : 'warn'}>{s.status || s.warn}</Note></div>}
    </>
  )
}

function Keys({ s, only }: { s: State; only?: number[] }) {
  return (
    <div>
      <p className="mb-1 text-[12.5px] text-sub">Atalhos (clique para trocar, Esc cancela, Delete remove)</p>
      {s.keys.map((k, i) => (only && !only.includes(i) ? null : (
        <button key={k.name} type="button" onClick={() => act('HK', i)} className={`flex h-9 w-full items-center justify-between rounded-lg px-2 text-[13px] hover:bg-white/10 ${s.capture === i ? 'bg-white/10' : ''}`}>
          <span>{k.name}</span>
          <span className={s.capture === i ? 'text-lime' : k.busy ? 'text-amber-300' : 'text-sub'}>{s.capture === i ? 'Pressione as teclas…' : (k.key || 'Sem atalho') + (k.busy ? ' (em uso)' : '')}</span>
        </button>
      )))}
    </div>
  )
}

function Sub({ page, s }: { page: Page; s: State }) {
  if (page === 'replay') {
    const f = s.replayOn ? Math.min(1, s.buffered / s.replaySec) : 0
    return (
      <>
        <Toggle label="Repetição instantânea" sub={s.replayOn ? 'Fica guardando em segundo plano' : 'Nada está sendo guardado'} on={!!s.replayOn} onClick={() => act('REPLAY')} />
        <div>
          <div className="h-2 overflow-hidden rounded-full bg-white/15"><div className="ml-auto h-full rounded-full bg-lime" style={{ width: `${f * 100}%` }} /></div>
          <p className="mt-2 text-[12.5px] text-sub tabular-nums">{f >= 0.995 ? `Últimos ${s.clipLen} prontos` : `${Math.floor(s.buffered)} s de ${s.clipLen} guardados`}</p>
        </div>
        <Seg label="Duração do clipe" options={LEN} value={s.lenIdx} onPick={(i) => act('LEN', i)} disabled={s.recording} />
        <Keys s={s} only={[0, 2]} />
      </>
    )
  }
  if (page === 'audio')
    return (
      <>
        <Toggle label="Som do computador" on={!!s.sys} onClick={() => act('SYS')} />
        <Slider label="Volume no clipe" value={s.sysVol} max={200} step={5} disabled={!s.sys} onChange={(v) => act('VSYS', v)} />
        <Line />
        <Toggle label="Microfone" on={!!s.mic} onClick={() => act('MIC')} />
        <Slider label="Volume no clipe" value={s.micVol} max={200} step={5} disabled={!s.mic} onChange={(v) => act('VMIC', v)} />
        <Note>100% é o volume original. Muda só o que vai para os clipes e gravações, não o que você ouve.</Note>
      </>
    )
  if (page === 'screen')
    return (
      <>
        <Slider label="Saturação" value={s.sat} max={200} onChange={(v) => act('SAT', v)} track="linear-gradient(90deg, #8d9491, #7fa9b4 30%, #47b5c4 50%, #55c07a 70%, #e8b04a 85%, #ef5b5b)" />
        <Seg options={['Normal', 'Viva', 'Jogo', 'Intensa']} value={[100, 120, 140, 170].indexOf(s.sat)} onPick={(i) => act('SATP', i)} />
        <Note tone={s.satOk ? undefined : 'bad'}>{s.satOk ? 'O ajuste é feito no hardware de vídeo: não pesa e não altera a cor dos clipes. Ao sair do VictusClip a tela volta ao normal.' : 'Nenhuma tela ligada aceitou o ajuste de saturação.'}</Note>
      </>
    )
  if (page === 'osd')
    return (
      <>
        <Toggle label="Estatísticas na tela" sub={s.keys[5].key ? `${s.keys[5].key} mostra e esconde` : 'Sem atalho'} on={!!s.osd} onClick={() => act('OSD')} />
        <Seg label="Posição" options={['↖', '↑', '↗', '↙', '↓', '↘']} value={s.osdPos} onPick={(i) => act('OPOS', i)} />
        <Seg label="Nível de detalhe" options={['Só FPS', 'Resumo', 'Detalhado']} value={s.osdLevel} onPick={(i) => act('OLEV', i)} />
        {s.osdLevel === 2 && <><Toggle label="Gráfico de FPS" on={!!s.osdGraph} onClick={() => act('OGRAPH')} /><Toggle label="Uso do processador por núcleo" on={!!s.osdCores} onClick={() => act('OCORES')} /></>}
        <Toggle label="Mostrar também nos clipes" on={!!s.osdClip} onClick={() => act('OCLIP')} />
        <Slider label="Tamanho do texto" value={s.osdScale} min={70} max={200} step={5} onChange={(v) => act('OSCALE', v)} />
        <Slider label="Contraste do texto" value={s.osdContrast} max={100} step={5} onChange={(v) => act('OCONT', v)} />
        <Slider label="Opacidade do fundo" value={s.osdAlpha} max={100} step={5} onChange={(v) => act('OALPHA', v)} />
        {s.osd && s.fpsDenied ? (s.fpsAsked ? <Note tone="good">Permissão concedida. Reinicie o notebook para o FPS aparecer.</Note> : <><Note tone="warn">O Windows só mostra o FPS com uma permissão, dada uma única vez.</Note><Button main onClick={() => act('OALLOW')}>Permitir leitura de FPS</Button></>) : null}
        <Note>FPS: quadros por segundo; ↓ é o 1% pior e ↑ o 1% melhor dos últimos 30 s. CPU: uso médio, ↑ núcleo mais carregado, temperatura e clock. GPU: uso, temperatura e memória de vídeo. Em jogos, use tela cheia em janela: na exclusiva a sobreposição não aparece.</Note>
      </>
    )
  if (page === 'driver') {
    const d = s.drv
    return (
      <>
        <div className="grid grid-cols-2">
          <div><p className="text-[12.5px] text-sub">Instalado</p><p className="text-2xl tabular-nums">{d.installed || '—'}</p></div>
          <div><p className="text-[12.5px] text-sub">Mais recente</p><p className={`text-2xl tabular-nums ${d.newer ? 'text-amber-300' : ''}`}>{d.latest || '—'}</p></div>
        </div>
        <Note tone={d.newer ? 'warn' : undefined}>{d.line}</Note>
        {d.busy && <div className="h-1.5 overflow-hidden rounded-full bg-white/15"><div className="h-full bg-lime" style={{ width: `${Math.max(0, d.pm) / 10}%` }} /></div>}
        {d.busy && !d.installing ? <Button onClick={() => act('DCANCEL')}>Cancelar download</Button> : d.latest ? <Button main={d.newer} disabled={d.busy || d.checking} onClick={() => act('DINST')}>{d.newer ? 'Baixar e instalar' : 'Reinstalar'} {d.latest}</Button> : null}
        <Button disabled={d.busy || d.checking} onClick={() => act('DCHECK')}>Verificar agora</Button>
        <Toggle label="Instalação limpa" sub="Zera os ajustes e perfis da NVIDIA" on={!!s.clean} onClick={() => act('DCLEAN')} />
        <Toggle label="Só o driver" sub="Não instala o NVIDIA App nem a telemetria" on={!!s.only} onClick={() => act('DONLY')} />
        <Toggle label="Avisar quando sair driver novo" sub="Verifica uma vez por dia" on={!!s.auto} onClick={() => act('DAUTO')} />
        <Seg label="Tipo de driver" options={['Game Ready', 'Studio']} value={s.studio} onPick={(i) => act('DTYPE', i)} disabled={d.busy} />
      </>
    )
  }
  return (
    <>
      <Seg label="Duração do clipe" options={LEN} value={s.lenIdx} onPick={(i) => act('LEN', i)} disabled={s.recording} />
      <Seg label="Qualidade (Mbps)" options={['12', '20', '35', '50', '80']} value={s.rateIdx} onPick={(i) => act('MBPS', i)} disabled={s.recording} />
      {s.monitors > 1 && <Seg label="Tela gravada" options={Array.from({ length: Math.min(4, s.monitors) }, (_, i) => `Tela ${i + 1}`)} value={s.monitor} onPick={(i) => act('MON', i)} disabled={s.recording} />}
      <Seg label="Quadros por segundo" options={['30', '60', '120', '144']} value={s.fpsIdx} onPick={(i) => act('FPS', i)} disabled={s.recording} />
      {s.fpsIdx > 1 && <Note>Mais liso, porém pesa mais no processador. Prefira 50 ou 80 Mbps. O vídeo só parece mais liso em um player e uma tela que passem de 60 Hz.</Note>}
      <Keys s={s} />
      <Toggle label="Iniciar com o Windows" on={s.autostart} onClick={() => act('AUTO')} />
      <Toggle label="Indicadores na tela" sub="Microfone, clipe e gravação" on={!!s.dot} onClick={() => act('DOT')} />
      <Seg label="Canto dos indicadores" options={CORNERS} value={s.indPos} onPick={(i) => act('IPOS', i)} disabled={!s.dot} />
      <Button onClick={() => act('PICK')}>Pasta: {s.folder}</Button>
      <Note>Criado e desenvolvido por BG053</Note>
    </>
  )
}

function App() {
  const { state: s, thumbs } = useHost()
  const [page, setPage] = useState<Page>('home')
  const go = (p: Page) => { setPage(p); if (p === 'driver') act('DOPEN') }
  const capture = s?.capture ?? -1
  useEffect(() => {
    const on = (e: KeyboardEvent) => {
      if (capture >= 0) {
        e.preventDefault(); e.stopPropagation()
        if (![16, 17, 18, 91, 92].includes(e.keyCode)) sendKey(e.keyCode, (e.altKey ? 1 : 0) | (e.ctrlKey ? 2 : 0) | (e.shiftKey ? 4 : 0))
      } else if (e.key === 'Escape') { if (page === 'home') act('CLOSE'); else setPage('home') }
      else if (e.key === 'F5' || (e.ctrlKey && !e.altKey)) e.preventDefault()
    }
    const menu = (e: Event) => e.preventDefault()
    window.addEventListener('keydown', on, true); window.addEventListener('contextmenu', menu)
    return () => { window.removeEventListener('keydown', on, true); window.removeEventListener('contextmenu', menu) }
  }, [capture, page])
  const bar = 'grid size-9 place-items-center rounded-lg hover:bg-white/15'
  return (
    <div className="flex h-full flex-col" style={{ backgroundColor: '#0c0f0e', backgroundImage: 'radial-gradient(420px 320px at 50% 285px, #2f5a1a, #0c0f0e00), radial-gradient(360px 300px at 100% 0px, #0f4a4a, #0c0f0e00)' }}>
      <header className="flex h-14 shrink-0 items-center gap-1 px-3">
        {page !== 'home' && <button type="button" aria-label="Voltar" className={bar} onClick={() => setPage('home')}><HugeiconsIcon icon={ArrowLeft02Icon} size={20} /></button>}
        <h1 className="flex-1 px-2 text-[17px] font-semibold">{TITLE[page]}</h1>
        {page === 'home' && <button type="button" aria-label="Configurações" className={bar} onClick={() => go('config')}><HugeiconsIcon icon={Settings02Icon} size={20} /></button>}
        <button type="button" aria-label="Fechar" className={bar} onClick={() => act('CLOSE')}><HugeiconsIcon icon={Cancel01Icon} size={20} /></button>
      </header>
      {s && <main className={`min-h-0 flex-1 overflow-y-auto ${page === 'home' ? 'px-2 pb-4' : 'flex flex-col gap-4 px-5 pt-2 pb-6'}`}>{page === 'home' ? <Home s={s} thumbs={thumbs} go={go} /> : <Sub page={page} s={s} />}</main>}
    </div>
  )
}
createRoot(document.getElementById('root')!).render(<App />)
