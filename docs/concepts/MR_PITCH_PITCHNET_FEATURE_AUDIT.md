# MR Pitch — аудит настроек и инструментов PitchNet

**Закреплённый upstream:** [SessionLoops/PitchNet @ `bf41c3b81a2b7abd74813a0638db26d22682ac6c`](https://github.com/SessionLoops/PitchNet/tree/bf41c3b81a2b7abd74813a0638db26d22682ac6c)  
**MR Studio:** этапы 1–3 интегрированы; этап 4 — #540.  
**Правило:** переносим возможности и поведение, а не интерфейс PitchNet. Не показываем контрол, пока его действие не поддержано моделью и runtime.

## 1. Что уже есть в MR Pitch

| Возможность | Алгоритм / модель MR Pitch | Контрол этапа 4 | Проверка |
|---|---|---|---|
| F0 analysis | SwiftF0 | Analyze, progress, Cancel, error state | MR Pitch Runtime; source identity; реальный WAV |
| Сегментация нот | GAME + NoteEdges | Нотные блоки по результатам Analysis | Границы и порядок нот на вокале/сольном инструменте |
| Pitch curve | Analysis.frames (Hz + confidence) | Контрастная кривая поверх waveform-силуэтов | Видимость вибрато, глиссандо, unvoiced gaps |
| Waveform notes | MR Studio Waveform cache | Амплитудный силуэт участка исходного WAV | Сравнить форму и длительность до/после pitch edit |
| Ручной pitch shift | PSOLA; PitchNoteEdit.semitones | Выделение одной ноты, drag, числовое поле с шагом 0,01 semitone | Drag, точное значение, прослушивание без изменения длительности |
| Semitone snap | Не DSP-функция; применяется к жесту редактирования | Snap; Shift временно включает fine drag | Проверить округление и fine override |
| Bypass / Reset | PitchInstance.bypass / edits | Bypass и Reset | A/B, Undo/Redo, Save/Open |
| Playback | Существующий MR Audio Engine + prepared PCM / ReadAhead | Общий транспорт и playhead | Play/Stop, отсутствие RT-работы |
| Zoom / Scroll / Follow | Нативная геометрия редактора | Независимый X/Y zoom через Ctrl/Alt+wheel, scrollbars, Follow | Горизонтальная и вертикальная навигация |

Модель текущего этапа намеренно узкая: `pitch::Analysis` содержит распознанные ноты и F0 frames; `PitchInstance` содержит analysis key, per-note semitone edits и bypass. В ней пока нет отдельных параметров timing, formant, vibrato, drift, amplitude или sibilant balance. Поэтому соответствующие регуляторы нельзя добавлять как декоративные элементы.

## 2. Редакторские инструменты PitchNet

| Инструмент / поведение upstream | MR Pitch: алгоритм и контрол | Этап | Проверка |
|---|---|---:|---|
| Select: выбор ноты, перемещение по высоте | PitchNoteEdit + одиночный выбор и drag | **4** | Нота и curve смещаются вместе; waveform и длительность неизменны |
| Fine pitch / точная высота | Semitone offset; числовое поле в центах | **4** | Шаг 0,01 semitone; проверить слухом |
| Snap to semitones | Реализован как настройка жеста редактора | **4** | Snap on/off, Shift fine override |
| Multi-note / box selection и group drag | Алгоритм per-note edits есть, полноценного Multi Edit в MR Pitch UI нет | **5** | Соседние клипы/дорожки, независимость edits, одна Undo-команда |
| Reference tracks | Session уже поддерживает отображение инстанций; полноценное reference-представление отсутствует | **5** | Соседние клипы и дорожки отображаются без случайного редактирования |
| Pitch Center / Pitch Drift quantize dialog | Текущая модель не хранит эти параметры | **6** | Сила коррекции, A/B и Undo/Redo |
| Pitch Drift handle | Отдельного параметра drift нет | **6** | Изменяется медленный тренд без разрушения вибрато |
| Vibrato handle | Отдельного параметра vibrato нет | **6** | Изменяется глубина/контур вибрато |
| Formant handle | Formant processing не входит в текущий PitchInstance | **6** | Сравнить форманты при неизменной основной высоте |
| Amplitude handle | Per-note gain отсутствует | **6** | Проверить уровень ноты и отсутствие клиппинга |
| Sibilant Balance | Detector алгоритм есть в основе, но labels/gain не представлены в MR Pitch Analysis/Instance | **6** | Согласованность voiced/sibilant/breath и A/B |
| Tilt Left / Right | Отдельной модели наклона pitch contour нет | **6** | Изменение наклона без изменения общей длительности |
| Smooth Left / Right | В upstream есть внутренние операции, но в закреплённой ревизии для них не создаются обычные видимые handles | **6**, только после уточнения UX | Проверить границы и отсутствие скачков |
| Draw: ручное рисование pitch curve | Отдельного edit-формата для anchors/curve нет | **6** | Preview, Apply/Cancel, Undo/Redo |
| Timing tool | Отдельного timing edit в PitchInstance нет | **6** | Границы нот, соседние общие границы, snap к сетке |
| Split / Merge note segments | Ручной редактор границ не реализован | **6** | Сохранение source coordinates и независимых edits |
| Scale snap / double-click snap | Требуются project-level scale/key и режимы Pitch Center / Scale / MIDI Reference | **6** | Chromatic/Scale и все варианты double-click |
| Chord lane | В MR Studio есть Chord Track, но overlay в MR Pitch не подключён | **7** | Совпадение chord timeline и pitch grid |
| Audio-to-MIDI / MIDI drag-export | Отдельный MR Pitch Audio-to-MIDI workflow не реализован | **7** | MIDI notes, velocity, timing и экспорт |

### Замечания по upstream UI

- В закреплённом PitchNet `PitchToolHandles` рисует handle типа `FinePitch`, но в `PitchToolController::applyOperation` нет соответствующей ветки применения этой операции. Не копировать этот handle как рабочий контрол; MR Pitch использует собственное числовое поле.
- `SmoothLeft` / `SmoothRight` существуют в enum и обработчике операций, но обычный `PitchToolHandles::updateHandles` не создаёт для них видимые handles. Не считать их полноценными пользовательскими контролами без отдельного UX-решения.
- Upstream PitchNet содержит group selection/drag, но полноценный Multi Edit относится к этапу 5 по плану MR Pitch.

## 3. Настройки PitchNet и распределение

| Настройка PitchNet | Исходное поведение | Решение MR Pitch |
|---|---|---|
| Snap to semitones | Включает/выключает хроматическое округление drag | **4** — рабочий toggle; в MR Studio хранится как пользовательская ViewSettings preference |
| Drag Snap Mode: Chromatic / Scale | Выбор хроматического или ладового snapping | Chromatic — **4**; Scale — **6**, после появления project-level scale context |
| Pitch Reference: 420–450 Hz, шаг 1 Hz, default 440 | Опорная настройка отображения/коррекции | **6** — нужен согласованный project-level tuning field и сериализация; не показывать временный регулятор |
| Scale root / mode | 12 тональных центров; режимы None, Chromatic, Major, Minor, Blues, Dorian, Harmonic Minor, Locrian, Lydian, Major/Minor Pentatonic, Melodic Minor, Mixolydian, Phrygian, Phrygian Dominant, Whole Tone | **6** — требуется хранение тональности/лада и тесты snapping |
| Double-click Snap Mode | Pitch Center / Scale / MIDI Reference | **6**; MIDI Reference зависит от reference tracks этапа 5 |
| Timeline display: Beats / Time; tempo, meter, grid division, drag snap | Настройки самостоятельной временной шкалы PitchNet | Не дублировать: источник времени, tempo, meter и transport — проект MR Studio |
| Synthesis Engine: PSOLA / Vocoder | Выбор способа resynthesis | Сейчас MR Pitch использует PSOLA. Не показывать Vocoder, пока он не интегрирован; AI resynthesis оценивать отдельно |
| Input type: Automatic / Vocal / Polyphonic | Override классификатора анализа | Монодический MVP; polyphonic не переносить в этап 5 автоматически — отдельное R&D по родительской Issue |
| Harmonic / Guided detector | Детекторы polyphonic режима | Вне текущего монодического scope |
| Render device | Выбор устройства AI Resynthesis при наличии нескольких устройств | Не нужен для текущего PSOLA path |
| Show Breaths and Sibilance | Визуализация дыхания/сибилянтов | **6** — после передачи детекторных labels в Analysis и определения отображения |
| Show Chord Track | Отображение chord lane | **7** — используем существующий MR Studio Chord Track |
| MIDI reference file / track / visibility | Загрузка MIDI reference и выбор дорожки | **5** — reference tracks |
| MIDI Drag / Export | Перетаскивание или сохранение MIDI | **7** — в рамках Audio-to-MIDI |
| Follow Playback | Следование за playhead | **4** — переиспользуется MR Studio follow-playhead preference |
| Live Audition | Отдельное прослушивание во время редактирования | В этапе 4 результат слушается через общий MR Studio transport; отдельный note-level audition не имитируется |
| Overview Visible | Дополнительная обзорная панель | Не блокирует этап 4; оценить после основного редактора |
| UI Brightness / Language | Глобальные настройки приложения | Использовать MR Studio Theme и настройки приложения |
| Track View Mode / DAW Track Colour | ARA/host view settings | Не относятся к нативному MR Pitch редактору |

## 4. Глобальные настройки PitchNet, которые не следует копировать в MR Pitch toolbar

- **Execution provider:** CPU / CUDA / DirectML / CoreML и GPU device selection.
- **Pitch detector:** RMVPE / FCPE / SwiftF0.
- **Threads:** runtime preference; в SettingsManager хранится, но не является контролом редактирования ноты.
- **Audio device:** driver, output, sample rate, buffer size, output channels — принадлежат аудиосистеме MR Studio.
- **Export settings:** формат, sample rate, bit depth и channels — использовать штатный MR Studio Export.
- **Debug overlays:** GAME chunks/values, note frames, UV interpolation, raw/cleaned/vocoder F0, delta/base pitch — диагностические представления, не обычные пользовательские регуляторы редактора.
- **Synthesis engine и AI render device** — настройки обработки, но показывать их можно только при наличии соответствующего MR Pitch backend.

## 5. Проверки соответствия

1. **Stage 4 GUI:** waveform silhouettes, pitch curve, note hit-testing, semitone snap, exact shift, zoom/scroll X/Y, follow, playhead, progress/cancel/error.
2. **Stage 4 model/runtime:** один edit создаёт одну ProjectStore command; Undo/Redo; Save/Open; source coordinates после move/trim/split; no inference on mouse move; worker-only PCM preparation.
3. **Stage 5:** multi-clip/multi-track reference и group edits без изменения невыбранных инстанций.
4. **Stage 6:** каждый параметр проверять отдельно на синтетическом и реальном вокальном/инструментальном материале, затем A/B и Undo/Redo.
5. **Stage 7:** chord alignment и Audio-to-MIDI, включая velocity/timing и экспорт.
6. GUI compile не подтверждает внешний вид. Визуальная и слуховая приёмка выполняется на Windows-кандидате, согласованном с пользователем.

## 6. Исходники аудита

- [ParameterPanel](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/ParameterPanel.h) — Pitch/Time/Rendering/Analysis/UI/MIDI cards.
- [ParameterPanel implementation](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/ParameterPanel.cpp) — ranges, menus, callbacks.
- [Project model](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/Models/Project.h) — scale, snap, reference Hz, timeline and MIDI reference state.
- [Pitch editor](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/PianoRoll/PitchEditor.cpp) — selection and note drag.
- [Pitch handles](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/PianoRoll/PitchToolHandles.cpp) and [controller](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/PianoRoll/PitchToolController.cpp) — per-note tools and operations.
- [Pitch operations](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/Utils/PitchToolOperations.cpp) — drift, vibrato, tilt, formant, amplitude, sibilant balance and smoothing.
- [Pitch drawing](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/PianoRoll/States/PitchDrawingHandler.cpp) and [timing](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/PianoRoll/States/TimingHandler.cpp).
- [Quantize dialog](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/Dialogs/QuantizePitchDialog.cpp), [scale utilities](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/Utils/ScaleUtils.h), [settings](https://github.com/SessionLoops/PitchNet/blob/bf41c3b81a2b7abd74813a0638db26d22682ac6c/Source/UI/Main/SettingsManager.h).
