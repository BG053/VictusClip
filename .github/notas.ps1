# notas.ps1 X.Y.Z : texto da pagina de uma versao = o que mudou nela (CHANGELOG.md) + os arquivos para baixar
param([Parameter(Mandatory)][string]$v)
$md = (Get-Content (Join-Path $PSScriptRoot '../CHANGELOG.md') -Raw -Encoding utf8) -replace "`r", ''
$m = [regex]::Match($md, "(?ms)^## $([regex]::Escape($v)) *\n(.*?)(?=^## |\z)")
if (-not $m.Groups[1].Value.Trim()) { throw "Falta dizer o que mudou: escreva a secao '## $v' no CHANGELOG.md" }
@"
$($m.Groups[1].Value.Trim())

**Downloads**
- **VictusClip-Setup-$v.exe**: instalador (recomendado).
- **VictusClip-$v.exe**: o app solto, sem instalar.

O executável não tem assinatura digital paga, então o Windows pode mostrar o aviso do SmartScreen na primeira vez.

Criado e desenvolvido por [BG053](https://github.com/BG053).
"@
