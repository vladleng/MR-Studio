# #217. Локальный ASIO baseline до #218/01.2

Точный SHA протестированной сборки — `52846e3bd29213eec6dbc110ee32126bbece8815`, merge PR #555. Windows 11 x64, build 26200, Ryzen 7 PRO 4750U, MSVC 19.51.36260.0, Release. Komplete Audio 6 MK2, Native Instruments ASIO 5.22.0.0 x64, 48 кГц, фактические блоки 128 сэмплов, выходы 1/2. PortAudio `873e3c83fbe2f57ebcf59083e627a3f8fa051ffe`, ASIO SDK 2.3.4.

14 физических прогонов, по 100 блоков прогрева и 4 000 измеренных блоков, один прогон на конфигурацию. Штатный `mrs_audio_check` отдельно подтвердил режим драйвера. Матрица измерена локальным стендом с `AudioEngine` и `AheadRenderer` того же SHA. Часы `steady_clock` охватывают `AheadRenderer::process` внутри физического колбэка. Обработка флагов `observe`, сохранение замера и вычисление пиков выполнены за пределами измеренного интервала. Граф таймлайна задаётся напрямую через `RenderGraph`.

- PCM — 10, 100, 1 000 или 10 000 неперекрывающихся клипов, один звучащий голос, один трек и worker, Process Off. Общий стерео PCM-источник, тихий тон 220 Гц, первый клип звучит на протяжении всей выборки. Профайлер DSP OFF и ON.
- Мониторинг и raw-запись — вход 1, тихий фоновый вход, Process Off, профайлер ON. Прочитано 524 800 кадров записи, без потерь и разрывов по счётчикам. Сверка с известным входным сигналом остаётся открытой.
- Streaming — 90-секундный стерео PCM16 WAV 48 кГц, один голос, Process Off и 1024, профайлер ON. Измерено около 11 секунд с файловым кэшем ОС. При 1024 ahead producer активен, максимум 153 мкс, без дисковых недочтений.
- VST3 — Blue Cat Gain 3 (Stereo) 3.5, заводское состояние, два инстанса в цепочке на каждом из двух треков. Профайлер ON, Process Off и 1024. Adaptive parallel выключен для вызова helper. В обоих прогонах работали callback и один helper, VST3 остался в device domain.

На 10 000 PCM-клипов p99/max составили **3 697/5 147 мкс OFF** и **3 764/5 288 мкс ON**. Превышений бюджета — **773/519** из 4 000. Флаги XR во всех 14 прогонах нулевые. Слуховая непрерывность отдельно не проверялась. Одной выборки на конфигурацию недостаточно для оценки накладных расходов профайлера.

## CSV

- `summary.csv` — агрегаты без прогрева, десятичная точка. Процентили nearest rank. Бюджет `128 / 48000` с. `xr_blocks` считает блоки хотя бы с одним флагом PortAudio ASIO.
- `raw/*-blocks.csv` — времена блоков в нс, флаг прогрева, размер, скалярные пики и XR. Биты XR — 1 input underflow, 2 input overflow, 4 output underflow, 8 output overflow.
- `raw/*-profile.csv` — накопительные счётчики заданий с прогревом. Времена заданий разных потоков могут перекрываться. Ожидание очереди и барьера, а также работа и ожидание дискового ReadAhead отдельно не измерены.

- `logs/*.log` — штатная проверка драйвера и журналы 14 прогонов, включая фактический буфер, счётчики движка и конфигурацию. Из штатного журнала сохранены только сведения о прогоне и результат.

## Повтор на Windows

`MRS_BASELINE_KIT` указывает на локальную копию исходного комплекта измерений с `probe.cmake`, `asio-baseline.cpp` и `Repeat.ps1`. Для новой машины подставьте в локальной копии `Repeat.ps1` свои пути к worktree и локальным кэшам SDK. Комплект стенда нужен для измерений матрицы. Штатная проверка драйвера доступна из репозитория.

~~~powershell
$sha = '52846e3bd29213eec6dbc110ee32126bbece8815'
git fetch origin
git worktree add --detach ../mr-studio-217-source $sha
$kit = $env:MRS_BASELINE_KIT
& (Join-Path $kit 'Repeat.ps1') -Step Build
& (Join-Path $kit 'Repeat.ps1') -Step Stock
& (Join-Path $kit 'Repeat.ps1') -Step Run
# Отдельный аппаратный повтор мониторинга / записи с известным сигналом на Input 1
& (Join-Path $kit 'Repeat.ps1') -Step Run -Modes monitor,record
~~~

Штатный диагност после сборки цели `mrs_audio_check` с `MRS_BUILD_ASIO=ON`:

~~~powershell
& $AudioCheck --list
& $AudioCheck --device $KompleteDeviceIndex --rate 48000 --buffer 128 --seconds 12 --tone --report stock-tone.json
~~~

Отдельные вызовы исходного стенда после сборки. Задайте `MRS_BASELINE_EXE` для `mrs_asio_baseline.exe`, `MRS_TEST_WAV` для сгенерированного стерео WAV (90 с, PCM16, 48 кГц, 220 Гц), `MRS_TEST_VST3` для модуля Blue Cat Gain 3 (Stereo). Запускайте по очереди при свободном ASIO.

~~~powershell
$probe = $env:MRS_BASELINE_EXE
New-Item -ItemType Directory -Force ./asio-rerun | Out-Null
foreach ($profile in 0,1) {
  foreach ($n in 10,100,1000,10000) {
    & $probe pcm $n $profile 0 "./asio-rerun/pcm-$n-profile$profile-process0" -
  }
}
& $probe monitor 1 1 0 ./asio-rerun/monitor-1-profile1-process0 -
& $probe record 1 1 0 ./asio-rerun/record-1-profile1-process0 -
foreach ($process in 0,1024) {
  & $probe stream 1 1 $process "./asio-rerun/stream-1-profile1-process$process" $env:MRS_TEST_WAV
  & $probe vst3 1 1 $process "./asio-rerun/vst3-1-profile1-process$process" $env:MRS_TEST_VST3
}
~~~

[Issue #217](https://github.com/vladleng/MR-Studio/issues/217) · [#218 и облачный baseline](https://github.com/vladleng/MR-Studio/issues/218#issuecomment-7590928373)
