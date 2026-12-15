# MR Studio

**MR Studio** — музыкальная студия (DAW) для Windows. В ней можно записывать и редактировать аудио и MIDI, собирать аранжировки, сводить треки и экспортировать готовый микс. **MR Live** — отдельное приложение для сцены: соберите сет-лист, подготовьте плейбэки и переключайтесь между номерами во время выступления.

## Что уже реализовано

- **Запись и аранжировка:** аудио- и MIDI-дорожки, редактирование клипов, секции и дорожка аккордов. Для MIDI есть Piano Roll и Drum Grid с панелью Velocity.
- **Сведение и экспорт:** микшер, плагины VST3, экспорт стереомикса в WAV или MP3.
- **Инструменты для работы с аудио:** MR Pitch для коррекции высоты отдельных нот в вокале и сольных партиях, локальное разделение микса на стемы и Audio-to-MIDI. Для разделения и распознавания MIDI могут потребоваться модели.
- **Работа на сцене в MR Live:** сет-листы, многоканальные плейбэки и предзагрузка виртуальных инструментов. Плейбэк для выступления можно подготовить в MR Studio.

## Скачать для Windows

Готовые публичные сборки находятся в [GitHub Releases](https://github.com/vladleng/MR-Studio/releases). Список выше описывает возможности актуального кода; более ранние публичные сборки могут включать не все из них.

## Для разработчиков

Правила работы — в [AGENTS.md](AGENTS.md), технические документы — в [docs/README.md](docs/README.md), задачи и приёмка — в [GitHub Issues](https://github.com/vladleng/MR-Studio/issues). Studio и Live используют общий Audio/MIDI Core, но выпускаются независимо.

## Карта репозитория

- [`apps/studio-desktop/`](apps/studio-desktop/) — desktop application и общий application layer.
- [`apps/studio-juce/`](apps/studio-juce/) — JUCE frontend, графический интерфейс.
- [`core/`](core/) — Shared Core, audio, MIDI, processing и модели.
- [`tests/`](tests/) — тесты поведения и контрактов.
- [`tools/ci/`](tools/ci/) — проверка и упаковка; GitHub Actions определяет порядок CI.
- [`assets/ui/mr-uds/`](assets/ui/mr-uds/) — общая библиотека GUI ресурсов.

## Основные контракты

[Архитектура](docs/ARCHITECTURE.md) · [Core](docs/CORE_CONTRACTS.md) · [Audio Engine](docs/AUDIO_ENGINE.md) · [ARA2](docs/ARA2_HOSTING.md) · [MIDI / Audio-to-MIDI](docs/AUDIO_TO_MIDI.md) · [MR Live](docs/MR_LIVE_NATIVE_INTEGRATION.md) · [MR Unified Design System](docs/MR_UNIFIED_DESIGN_SYSTEM.md).

**История изменений** хранится в Git, закрытых Issues, PR и запусках Actions. Устаревшие описания этапов не являются спецификацией текущего поведения.
