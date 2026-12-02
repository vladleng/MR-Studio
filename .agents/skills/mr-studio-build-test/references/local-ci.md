# Local CI — worker, профили и локальный кандидат

Только LOCAL. Worker работает отдельным процессом Windows вне DSH; агент и пользователь
не открывают терминалы вручную. Полномочия, Git и приёмку определяет [AGENTS.md](../../../../AGENTS.md),
объём проверки — [SKILL.md](../SKILL.md).

## Запуск

```powershell
python tools/ci/local_ci.py submit            # check по текущему коммиту (нужен чистый worktree)
python tools/ci/local_ci.py submit --profile candidate --product auto
python tools/ci/local_ci.py status 7          # этапы, логи, quiet_for, путь пакета
python tools/ci/local_ci.py stop 7            # только дерево процессов этого прогона
```

`submit` сам поднимает worker: сначала отсоединённым процессом, при запрете — через
Windows Task Scheduler, затем через автозапуск (ярлык в Startup). Живой worker
переиспользуется по `build/local-ci/worker.lock`; повторного запуска не требуется.
Фоновый worker запускается через планировщик Windows без консольного окна (`pythonw`),
поэтому прерывание терминала или инструментального вызова не обрывает сборку и не
порождает «User interrupt». Для сценариев с внешним управлением есть `--no-autostart`.
Ручной запуск нужен только для отладки: `tools/Start-LocalCI.cmd` (он же ставит
автозапуск через `tools/Install-LocalCI-Autostart.ps1`).

`--sha <полный SHA>` обязателен при изменённом worktree: `check` снимает изолированный
worktree, `candidate` требует чистый checkout на этом SHA. Незакоммиченные правки не
проверяются.

## Профили

| Профиль | Этапы | Результат |
| --- | --- | --- |
| `check` | Source Preflight → Fast Core → GUI Compile → Packaging Contracts | проверка коммита; пакета не создаёт |
| `candidate` | Source Preflight → Configure → Configured Resources → Build → Staging → Package | пакет в `build/deliveries` |

`candidate` по умолчанию собирает **только затронутый продукт** (`--product auto`):
`apps/studio/**` → Studio, `apps/live/**` и `live/**` → Live, общий код
(`core/`, `cmake/`, `third_party/`, `CMakeLists.txt`, `assets/`) → Both. Явно:
`--product studio|live|both`.

## Инкрементальность

- Дерево сборки — то же, что у `tools/Build-Local.ps1`: `build/local-windows/<product>`.
  Кандидат не создаёт параллельное дерево и не делает clean/rebuild.
- Configure выполняется только при расхождении профиля (генератор, `MRS_BUILD_*`, SDK-пути,
  `CMAKE_HOME_DIRECTORY`, ARA-плагины) — как `-Step Test` в `Build-Local.ps1`. Иначе этап
  помечается `skipped: profile cache unchanged`.
- Инкрементальность определяет состояние дерева: после смены набора исходников/ресурсов
  возможна полная пересборка, дальше пересобираются только затронутые файлы. Проверка
  кандидата без изменений кода занимает секунды (build ≈ 8 с, упаковка ≈ 1 с).
- Если нужно пересобрать дерево заново — это отдельное осознанное действие, а не часть
  кандидата.

## Параллелизм

`--jobs auto` (по умолчанию) — половина логических CPU в диапазоне 4…12: 16 логических
ядер → 8. Значение записывается в отчёт прогона. Явное число (`--jobs 6`) переопределяет.
Тот же расчёт использует `tools/Build-Local.ps1` (`-Jobs auto`) и GUI Compile.

## Packaging Preflight и пакет

1. **Source Preflight** (до компиляции): `version.hpp` → баннер, `cmake/Juce.cmake`,
   `CMakeLists.txt`, исходные входы упаковки (`Package-Inputs.ps1`, фаза `source`).
2. **Configured Resources** (после configure, до build): `Info.txt` JUCE-приложений по профилю.
3. **Staging** (после build, до длительных тестов): `Package-Windows.ps1 -StageOnly` —
   реальные EXE, PE-версии и обязательные входы.
4. **Package**: `Package-Windows.ps1` + `Verify-Package.ps1` (манифест `SHA256.json`,
   allowlist, PE-версии, правила ARA/Live). Каталог пакета и счётчик файлов — в `status`.

LOCAL и CLOUD разделяют проверки версий: LOCAL берёт версии из `version.hpp` и не требует
синхронного `run-name` workflow (`verify_package_versions.py --local`); CLOUD по-прежнему
требует совпадения баннера и `run-name`. Целостность пакета проверяется одинаково.

`--test-regex` добавляет перед упаковкой этап `tests` (CTest по уже собранному дереву);
без него `CI_TEST_RESULT` честно равен `not-run`.

## Безопасность процессов

- Worker хранит PID каждого этапа и останавливает только дерево этого PID
  (`build_processes.stop_tree` → `taskkill /T` по нему). Массовое завершение компиляторов
  (`taskkill /IM`, завершение по имени) запрещено.
- `stop` отказывает, пока дерево проявляет активность (прирост CPU за интервал).
  `--force` — только при доказанно зависшем процессе.
- Отсутствие вывода не признак зависания: `status` показывает `quiet_for` и `pid_alive`.
- Прерванный прогон не получает PASS и не повторяется автоматически — нужен новый `submit`.

## Каталоги и ограничения

- Очередь и отчёты: `build/local-ci` (`queue.sqlite3`, `runs/<id>/`, `worker.log`).
- Временные каталоги прогона: `build/ci-t/<id>` (или `--scratch-root` при упоре в Win32
  `MAX_PATH`); `TEMP`/`TMP` дочерних процессов перенаправляются туда же.
- Worker ничего не скачивает; SDK — по `tools/ci/sdk-lock.json`.
- Прогон требует Python 3.9+, Git, Windows PowerShell и готового окружения VS 18.
- Локальный пакет — развитие-артефакт, не замена CLOUD-кандидата и не пользовательская
  приёмка; ASIO/MIDI/DPI проверяются только на оборудовании.
- Правки файлов Local CI сохраняют их кодировку, BOM и EOL; логи пишутся UTF-8 без BOM.
