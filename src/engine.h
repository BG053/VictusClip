#pragma once
#include "common.h"
struct EngineEvents {                                        // chamados de threads internas
    std::function<void(bool ok, std::wstring text)> clipSaved, recordStopped;
    std::function<void(std::wstring)> failed, warned;
};
struct EngineStats { bool running = false, recording = false; double bufferedSec = 0, recordSec = 0, bufferMB = 0; int width = 0, height = 0; uint64_t frames = 0, late = 0; };
bool engineStart(const Config& c, const EngineEvents& ev);   // assincrono; erros chegam por failed
void engineStop();                                           // encerra gravacao em andamento com seguranca
bool engineRunning();
void engineSetAudio(const Config& c);                       // liga, desliga e muda volumes na hora
bool engineSaveClip(const std::wstring& path);               // false se nao ha o que salvar
bool engineRecordStart(const std::wstring& path);
void engineRecordStop();
EngineStats engineStats();
struct EngineShot { int w = 0, h = 0; std::vector<uint32_t> px; };
EngineShot engineShot();                                     // miniatura da tela no momento em que o clipe foi pedido
extern bool g_syncTest;                                     // teste: injeta bloco branco e tom a cada segundo
struct MonitorInfo { std::wstring name; int w, h; };
std::vector<MonitorInfo> listMonitors();
