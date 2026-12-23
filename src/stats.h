#pragma once
#include "common.h"
struct Stats {
    double fps = -1, fpsAvg = 0, fpsLow = 0, fpsMax = 0; std::vector<float> fpsHist;      // -1 = programa em foco nao desenha quadros
    double cpu = 0, cpuGHz = 0, cpuGHzMax = 0, cpuTemp = 0; std::vector<float> cores;
    bool gpuOk = false; int gpu = 0, gpuMHz = 0, gpuTemp = 0; double gpuW = 0, vram = 0, vramTotal = 0;
    double ram = 0, ramTotal = 0, appRam = 0; bool fpsDenied = false;
};
void statsStart(std::function<void()> onUpdate);             // 2 leituras por segundo em thread propria
void statsStop();
Stats statsGet();
int allowFpsMain(const std::wstring& sid);                   // elevado: adiciona o usuario a "Usuarios de log de desempenho"
int requestAllowFps();                                       // pede UAC e chama a funcao acima
