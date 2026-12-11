# PR #556. Четыре аппаратных замера после оптимизации

Исходники aa7edceff09094c1b8d925fb0a5b15b5c23ae18f. Родитель коммита — базовая
сборка 52846e3bd29213eec6dbc110ee32126bbece8815. Отдельный detached worktree.
Собрана только Release-утилита mrs_asio_baseline из сохранённого MRS_BASELINE_KIT
с библиотеками нового SHA. Использованы тот же probe.cmake, asio-baseline.cpp,
MSVC 19.51, PortAudio и локальные ASIO/VST3 SDK. Движок и стенд не редактировались.

Komplete Audio 6 MK2 через ASIO, фактические 48 кГц / 128, Process Buffer Off,
один worker, один трек и один звучащий PCM-клип. На конфигурацию 100+4 000
блоков. Порядок как в исходной серии: OFF, затем ON, в каждой 1 000 → 10 000.
Хронометраж обрамляет AheadRenderer::process внутри физического колбэка.
Late считается на фактическом периоде 128/48000, XR — блоки с флагами PortAudio.
Сводка использует nearest rank и исключает прогрев. Один прогон на конфигурацию.

Сравниваются соответствующие исходные CSV из a527668d, путь
docs/diagnostics/217-asio-baseline/raw. Повторы из followup не включены
в основную таблицу, поскольку для 1 000 клипов в них нет парных замеров.
before-reference.csv хранит пересчитанные показатели и SHA256 исходных CSV.
summary.csv хранит показатели после оптимизации и SHA256 новых CSV.
comparison.csv хранит сопоставленные p99, max, Late, XR и отношение p99.
Сравнение пиков CSV проверяет только скалярный пик блока.

Команды из основной папки репозитория в PowerShell:

    git fetch origin refs/pull/556/head
    git worktree add --detach <выделенный-worktree> aa7edceff09094c1b8d925fb0a5b15b5c23ae18f
    & ./build/218-asio-after-aa7edcef/Build-And-Measure.ps1
    python ./build/218-asio-after-aa7edcef/Compare.py <папка-run>

Скрипты повтора и исходники локального MRS_BASELINE_KIT хранятся отдельно.
Параметры сборки и запуска приведены ниже. Готовый Studio/Live EXE на этом SHA не найден в локальных пакетах
и среди артефактов PR. В Windows JUCE GUI compile опубликована сводка CI.
Ручные GUI и слуховые проверки остаются открытыми.

## Команды стенда с переносимыми путями

В Windows PowerShell задайте переменные с путями к локальному checkout, сохранённому
`MRS_BASELINE_KIT`, кэшу SDK и новой папке результатов. Каталог комплекта содержит
неизменённые `probe.cmake` и `asio-baseline.cpp`. Включённый ASIO-стрим другой DAW
нужно освободить перед началом. Команды ниже предназначены для повтора на физическом ПК.

~~~powershell
$sha = 'aa7edceff09094c1b8d925fb0a5b15b5c23ae18f'
$source = $env:MRS_AFTER_WORKTREE
$kit = $env:MRS_BASELINE_KIT
$sdk = $env:MRS_SDK_CACHE
$asioZip = $env:MRS_ASIO_SDK_ZIP
$out = $env:MRS_AFTER_OUTPUT
git fetch origin refs/pull/556/head
git worktree add --detach $source $sha
New-Item -ItemType Directory -Force "$out/temp","$out/run" | Out-Null
$env:TEMP = "$out/temp"
$env:TMP = $env:TEMP
& "$source/tools/Enter-DevEnvironment.ps1" -BuildToolsOnly
cmake -S $source -B "$out/bin" -G 'Visual Studio 18 2026' -A x64 -DBUILD_TESTING=OFF -DMRS_BUILD_ASIO=ON -DMRS_BUILD_DESKTOP=OFF -DMRS_BUILD_JUCE_UI=OFF -DMRS_BUILD_LIVE=OFF -DMRS_BUILD_ARA=OFF -DMRS_BUILD_VST3=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON "-DMRS_ASIO_SDK_ZIP=$asioZip" "-DFETCHCONTENT_SOURCE_DIR_PORTAUDIO=$sdk/portaudio" "-DMRS_VST3_SDK_ROOT=$sdk/vst3" "-DCMAKE_PROJECT_TOP_LEVEL_INCLUDES=$kit/probe.cmake"
cmake --build "$out/bin" --config Release --target mrs_asio_baseline --parallel 8
$probe = "$out/bin/Release/mrs_asio_baseline.exe"
foreach ($profile in 0,1) {
    foreach ($clips in 1000,10000) {
        $prefix = "$out/run/pcm-$clips-profile$profile-process0"
        & $probe pcm $clips $profile 0 $prefix - 2>&1 | Tee-Object "$prefix.log"
        if ($LASTEXITCODE) { throw "Run failed: $prefix" }
    }
}
~~~

Исходные блоки и накопительные профили лежат в `raw/`, журналы каждого прогона
в `logs/`. Все четыре прогона завершились с фактическим буфером 128. После
прогрева во всех 16 000 блоках было 0 превышений бюджета и 0 флагов XR.
