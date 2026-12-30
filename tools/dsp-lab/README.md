# MR DSP Lab · Windows x64

Автономная консольная лаборатория для сравнения нативного тестового DSP и VST3.
Использует хост MR Studio (`mrs_processing`, `mrs_vst3`) и JUCE 9.0.3 для FFT,
JSON и дочерних процессов. Звуковое устройство, запущенная Studio и MR Live не нужны.

## Быстрый старт

Из корня репозитория в PowerShell после сборки выполните

```powershell
$lab = '.\build\dsp-lab\tools\dsp-lab\Release\mr_dsp_lab.exe'
& $lab inspect '.\build\dsp-lab\tools\dsp-lab\Release\lab_peak.vst3'
& $lab run tools/dsp-lab/peak.json build/my-peak
& $lab run tools/dsp-lab/filters.json build/my-filters
& $lab run tools/dsp-lab/fixture.json build/my-gain
```

Откройте `build/my-peak/index.html`. В первых 12 строках две разные реализации
одного фильтра должны совпасть. В последних шести Q специально различается.
Ссылки dB, Phase и Wave открывают парные графики. Data показывает значения и
параметры. Для повторного запуска укажите новую папку. Все относительные пути
отсчитываются от рабочего каталога команды. Ничего устанавливать в VST3 не нужно.

## Отдельная сборка

В Developer PowerShell с CMake из VS 2026 и локальными SDK проекта выполните

```powershell
cmake -S . -B build/dsp-lab -G "Visual Studio 18 2026" -A x64 `
  -DMRS_BUILD_DSP_LAB=ON -DMRS_BUILD_VST3=ON -DBUILD_TESTING=ON `
  -DMRS_BUILD_DESKTOP=OFF -DMRS_BUILD_JUCE_UI=OFF -DMRS_BUILD_LIVE=OFF `
  "-DMRS_VST3_SDK_ROOT=$PWD/build/sdk/vst3" "-DMRS_JUCE_SDK_ROOT=$PWD/build/sdk/juce"
cmake --build build/dsp-lab --config Release --target mr_dsp_lab --parallel 1
ctest --test-dir build/dsp-lab -C Release -R '^dsp_lab_cli$' --output-on-failure
```

Повторная сборка использует тот же каталог. Python 3 нужен для теста CLI.
При BUILD_TESTING=OFF не создаются тестовые плагины. В обычных сборках проекта
MRS_BUILD_DSP_LAB по умолчанию выключен.

## Сценарий

Скопируйте пример и укажите в `plugin` путь к разрешённому для исследования
VST3 (файл или пакет). Команда `inspect` показывает классы и параметры стереоэффекта
при 48 кГц и блоке 512. Если классов несколько, задайте `classId` из вывода.
Проверяйте поле `error` у каждого класса. Работа идёт через штатный интерфейс VST3.

- Стенд перебирает декартово произведение `cases × rates × blocks × signals`.
  Каждая точка `cases` задаёт имя, `native` и набор `parameters` с числовыми
  VST3 ParamID в виде строк и нормализованными значениями 0…1. Пересчёт в дБ
  или Гц зависит от конкретного плагина. Например, у lab_peak параметр 10
  задаёт от −12 до +12 дБ, 0.75 соответствует +6 дБ. Фиксированы 1500 Гц и Q=2.
  Можно переопределять plugin, classId, alignSamples и levelDb для каждой точки.
- Без plugin укажите второй нативный фильтр в `reference`. Типы `native` и
  `reference` — gain (gainDb), peak (hz, q, gainDb), lowpass и highpass (hz, q).
  Это контрольные фильтры второго порядка и регулятор уровня.
- `samples` — степень двойки 1024…1048576, по умолчанию 32768. Частота 8000…384000 Гц,
  блок 1…8192. `levelDb` задаёт пиковый уровень генератора от −100 до 0 dBFS
  (обычно −18). Сигналы — impulse, sine (`toneHz` по умолчанию 1000),
  sweep (логарифмический от 20 Гц до 0.45 Fs), noise (MT19937, `seed` 42),
  step (четыре ступени от нуля до заданного уровня).
- Новый процесс и экземпляр на точку, начальное состояние плагина и заданные
  параметры, прогрев тишиной, 32-bit stereo, одинаковый сигнал L/R,
  анализ левого канала. Хост использует режим VST3 realtime без устройства.
  Сохраняются доступные хосту значения. Скрытое состояние, случайный шум
  сторонних эффектов и внутренние пресеты автоматически не восстанавливаются.
- Обработка VST3 идёт на отдельном потоке внутри дочернего процесса. Параметр
  `warmupBlocks` задаёт от 1 до 8192 блоков тишины перед измерением для обоих
  процессоров (по умолчанию 4). Для эффектов с асинхронным запуском увеличьте
  прогрев и проверьте повторяемость на нейтральном тракте и при заведомом
  изменении усиления. Запись значений в отчёте сама по себе не подтверждает
  изменение звука. Таймер обработки исключает прогрев.
- `alignSamples` по умолчанию −1 берёт задержку VST3 после прогрева и дописывает
  тишину в конце. Изменение задержки во время замера даёт ошибку. У MRS Test Gain
  заявлено 7 сэмплов при фактической задержке 0, поэтому fixture.json явно
  выбирает 0. В lab_peak задержка 17 сэмплов физически реализована.
- `timeoutMs` по умолчанию 60000 на точку, включая запись графиков. После
  ошибки исполнителя серия продолжается. Код возврата 0 означает выполнение,
  1 — ошибку, 2 — неверную команду. Изоляция защищает от падения процесса,
  не ограничивает права плагина. Запускайте только доверенные модули.

## Чтение результатов

`summary.json` содержит все условия, результаты и ошибки. По каждой точке
сохраняются job.json, result.json при успехе и waveform.csv с полным сигналом.
На графике импульса показаны первые 512 отсчётов. Разность всегда native минус
reference. rmsError и maxError выражены в линейной амплитуде.

Только для impulse строятся eq.csv, magnitude.svg и phase.svg. FFT импульсного
отклика делится на амплитуду входа. Шаг частоты Fs/N, нижняя граница −140 дБ,
фаза в градусах, разность приведена к ±180°. Максимумы считаются от 20 Гц до
20 кГц в пределах Найквиста на частотах, где оба уровня выше −90 дБ.
Увеличьте samples, если отклик не затухает в пределах окна.

Оценки рассчитаны на одну изолированную полосу линейного фильтра. Для пика
частота берётся по экстремальному бину, ширина по пересечениям половины усиления
в дБ относительно базы, Q с обратной билинейной коррекцией. Для ФНЧ/ФВЧ
с перепадом между DC и Найквистом свыше 30 дБ измеряются частота половинной
мощности и изменение уровня между первой и второй октавами в сторону подавления,
если они доступны. Для сложных форм используйте саму кривую. В области нулевой
амплитуды фаза неопределённа.

processMs — суммарное время вызовов обработки, realtimePercent — доля длительности
аудио, renderCyclesPerFrame — циклы потока на кадр с копированием и таймерами.
Загрузка плагина, прогрев и экспорт исключены. Это локальные замеры короткого
рендера. Они зависят от нагрузки ПК и не характеризуют ASIO или xrun.

## Расширение и границы

Новый анализатор принимает `const Measurement&` из analysis.h и регистрируется
в списке `analyse`. Он получает условия, вход, выровненные выходы, каталог и JSON.
Менять хост и протокол запуска не требуется. Тест test.py проверяет передаточные
функции независимо через аналоговый прототип с билинейным преобразованием.

Для SSL 4K E сначала подтвердите разрешение на такой анализ и действующую
лицензию. После этого отдельно проверьте настройки Brown, Black и Orange,
отключив dynamics и saturation. Не переносите ID или шкалы из тестового VST3.
Отчёты могут содержать локальные пути, не публикуйте их без проверки.

Дальнейшие этапы только запланированы. Dynamics — порог, коэффициент, колено,
атака, отпускание и детекторы компрессоров, лимитеров и гейтов. Nonlinear —
гармоники, THD, IMD, алиасинг, уровень и передискретизация. Spatial — реверберация,
задержка и стерео. Performance — нагрузка, задержка и стабильность множества
экземпляров. Regression — контроль звучания нативных эффектов после обновлений.

## MR Strip EQ

The original EQ engine is shared by the standalone lab and the native MR Strip
processor. The model registry has stable IDs: Classic (constant-Q), Focus
(gain-dependent narrower bandwidth), Smooth (broader bandwidth). The same
frequency and gain values are kept when selecting a different model. LF/HF
offer shelf or bell; 12 dB/oct HP and LP can be enabled independently.
The old Channel EQ is unchanged. No proprietary plugin code or fitted curves
are embedded in these profiles.

Run the included comparison from the repository root:

```powershell
& build/dsp-lab/tools/dsp-lab/Release/mr_dsp_lab.exe run tools/dsp-lab/console-eq.json build/my-mr-strip
```

Open `build/my-mr-strip/index.html`. This compares each original model to
Classic in identical settings, with three sample rates and two block sizes.
The new native EQ parameter IDs reserve 0..99 for the EQ section. Later MR
Strip modules can add separate stable ID ranges without changing existing
project parameter IDs.

Projects containing MR Strip use a new native insert kind. Existing projects
remain readable; older MR Studio builds do not recognize this new insert kind.