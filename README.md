# Vortex64

Кроссплатформенный комплекс системной диагностики, аппаратной телеметрии, мониторинга датчиков и бенчмарков для **Windows 10/11 (x64)** и **Arch Linux (x86_64)**, написанный на C++20 и Dear ImGui.

---

## Основные возможности

### 1. Диагностика оборудования и низкоуровневый доступ
- **Процессор и CPUID**: определение архитектуры, техпроцесса, степпинга, флагов инструкций (AVX2, AVX-512, AES-NI, SHA и др.), кэшей L1/L2/L3 и измерение частоты TSC.
- **Системная плата, BIOS, ACPI и SMBIOS**: декодирование таблиц SMBIOS, ACPI-таблиц (RSDP/RSDT/XSDT/MCFG) и пространства PCIe ECAM.
- **Оперативная память и SPD**: чтение профилей и таймингов модулей ОЗУ (JEDEC / XMP / EXPO) через SMBus (Ring-0 на Windows / `i2c` EEPROM на Linux).
- **Графика и дисплеи (EDID)**: видеоадаптеры (DXGI / DRM), декодирование EDID мониторов (модель, серийный номер, диагональ, поддерживаемые разрешения).
- **Накопители и S.M.A.R.T.**: NVMe / SATA диски, состояние здоровья, температура, наработка и атрибуты.
- **Устройства и сеть**: перечень PCI / PCIe и USB устройств, сетевые адаптеры, IP/MAC/шлюз.
- **Ring-0 / Kernel доступ**:
  - **Windows**: собственный WDM-драйвер `hwaccess.sys` для чтения MSR, I/O-портов, конфигурации PCI и физической памяти (с синхронизацией через стандартные мьютексы `Access_SMBUS.HTP.Method`, `Access_ISABUS.HTP.Method`, `Access_PCI`). При недоступности драйвера программа работает в безопасном режиме **Ring-3**.
  - **Arch Linux**: нативная работа через `/dev/cpu/*/msr`, `/dev/port`, `/sys/bus/pci/devices`, `/sys/class/hwmon`, `/sys/class/drm`, `/sys/firmware/{dmi,acpi}`.

### 2. Мониторинг и датчики в реальном времени
- **Датчики (Live)**: температуры (CPU DTS, материнская плата Super I/O, GPU, диски), напряжения, обороты вентиляторов, энергопотребление (RAPL), частоты и загрузка.
- **SensorPanel & RemoteSensor**: настраиваемая панель виджетов и встроенный HTTP-сервер для просмотра телеметрии в браузере с другого устройства.
- **OSD, трей и оповещения (Alerts)**: экранный оверлей, иконка в трее (Windows), экспорт в Shared Memory (RTSS), логирование в CSV/HTML и правила срабатывания тревог.

### 3. Аудит ОС, программ и безопасности
- Сведения об ОС, времени работы и диагностика батареи (износ, ёмкость, мощность).
- Список активных процессов, служб/драйверов (`systemd` на Linux), автозагрузки, установленных программ/обновлений (`pacman` на Arch Linux), переменных среды, сертификатов и параметров безопасности (Secure Boot, LUKS/BitLocker, TPM, фаервол).

### 4. Бенчмарки, стресс-тест и диагностика
- **Кэш и память**: пропускная способность чтения/записи/копирования (AVX2/SSE2) и задержка (pointer-chasing) для L1, L2, L3 и ОЗУ.
- **ЦП и FPU**: CPU Queen, ZLib, AES, SHA3, FPU Julia (FP32), Mandel (FP64), SinJulia (FP80), Ray-Trace.
- **GPGPU**: OpenCL (Windows/Linux) + Direct3D 11 Compute fallback (Windows).
- **Диски**: линейное чтение/запись и случайный 4K IOPS / время доступа.
- **Стабильность подключения к сети**: пинг до шлюза и внешнего хоста, джиттер, потеря пакетов, DNS-задержка, скорость скачивания и выгрузки (HTTPS), а также непрерывный график стабильности соединения.
- **Стресс-тест системы** и **тест монитора** (битые пиксели, равномерность, геометрия, градиенты, ghosting).

### 5. Генератор отчётов, CLI и автообновление
- Экспорт отчётов в форматы **HTML, TXT, XML, CSV, INI** с выбором профиля (`summary`, `hardware`, `software`, `full`) через UI или консольную утилиту `vortex64-cli`.
- Встроенный **автообновлятор с GitHub Releases** (`PlasmaXY11533/Vortex64`) для Windows и Arch Linux.

---

## Структура проекта

| Каталог / файл | Назначение |
| :--- | :--- |
| `include/vortex64/` | Общие заголовки C-ABI (`ioctl.h`, `version.h`) |
| `driver/` | Исходники WDM-драйвера ядра Windows (`hwaccess.sys`) |
| `core/` | Модуль аппаратного обнаружения, SMBIOS/ACPI, аудита ОС, отчётов и автообновления |
| `sensors/` | Движок датчиков (Super I/O, DTS/RAPL, hwmon), логирование, HTTP-сервер, трей и OSD |
| `benchmarks/` | Тесты производительности (CPU/FPU, RAM, GPGPU, Disk, Network) и стресс-тест |
| `ui/` | Графический интерфейс Dear ImGui (DirectX 11 на Windows, SDL2 + OpenGL 3 на Linux) |
| `cli/` | Консольная утилита `vortex64-cli` для отчётов, проверки драйвера и обновлений |
| `tests/` | Юнит- и ABI-тесты (`vortex64-tests`) |
| `packaging/arch/` | `PKGBUILD` и `.desktop` для Arch Linux |
| `scripts/` | Вспомогательные скрипты (`setup_dev_driver.ps1`, `make_icon.py`, `set_pe_checksum.py`) |

---

## Сборка из исходников

### Windows (CMake + MSVC)
```powershell
cmake -B build -DCMAKE_BUILD_TYPE=Release -DVORTEX64_BUILD_TESTS=ON
cmake --build build --config Release --parallel
.\build\bin\Release\vortex64-tests.exe
.\build\bin\Release\vortex64.exe
```

### Windows (LLVM-MinGW / Clang + GNU Make)
```powershell
mingw32-make -j4 user gui tests
.\build\bin\vortex64-tests.exe
.\build\bin\vortex64.exe
```

### Arch Linux (нативно через `PKGBUILD`)
```bash
cd packaging/arch
makepkg -si
```

### Arch Linux (вручную через CMake + Ninja)
```bash
sudo pacman -S --needed base-devel cmake ninja gcc sdl2 libglvnd curl libx11
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DVORTEX64_BUILD_TESTS=ON
cmake --build build --parallel
./build/bin/vortex64-tests
./build/bin/vortex64
```

---

## Настройка Ring-0 драйвера (`hwaccess.sys`) на Windows

Для полного доступа к температурам CPU (DTS), энергопотреблению (RAPL) и датчикам материнской платы требуется включённый режим тестовой подписи (`testsigning`) и доверие к сертификату драйвера:

1. Убедитесь, что **Secure Boot** отключён в BIOS/UEFI (при включённом Secure Boot Windows блокирует `bcdedit /set testsigning on`).
2. Откройте **PowerShell от имени администратора** и выполните:
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File ".\scripts\setup_dev_driver.ps1" -EnableTestSigning
   ```
3. Перезагрузите компьютер, если скрипт включил `testsigning`.

> Без драйвера `hwaccess.sys` программа автоматически работает в режиме **Ring-3**.

---

## Примеры использования CLI (`vortex64-cli`)

```bash
# Сгенерировать полный HTML-отчёт на русском без лишнего вывода
vortex64-cli --report report.html --profile full --ru --silent

# Проверить наличие новой версии на GitHub
vortex64-cli --check-update

# Вывести версию программы
vortex64-cli --version
```
