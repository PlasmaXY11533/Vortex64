#pragma once

#include "app.hpp"

namespace vortex64 {

struct PageHintMeta {
    const char* title;
    const char* data_summary;
    const char* use_case;
    const char* page_tip;
};

inline PageHintMeta get_page_hint_meta(NavPage page, bool ru) noexcept {
    auto pick = [ru](const char* r_t, const char* e_t,
                     const char* r_d, const char* e_d,
                     const char* r_u, const char* e_u,
                     const char* r_p, const char* e_p) -> PageHintMeta {
        return ru ? PageHintMeta{r_t, r_d, r_u, r_p} : PageHintMeta{e_t, e_d, e_u, e_p};
    };

    switch (page) {
        case NavPage::ComputerSummary:
            return pick(
                "Суммарная информация", "System Summary",
                "Ключевая конфигурация: модель ЦП и частота TSC, ОЗУ, видеоадаптеры, мониторы, диски и статус драйвера Ring-0.",
                "Core hardware overview: CPU & TSC clock, RAM capacity, GPUs, monitors, storage drives, and Ring-0 driver state.",
                "Быстрая оценка железа, инвентаризация ПК и проверка работоспособности ядерного драйвера.",
                "Quick hardware verification, PC inventory, and Ring-0 driver connectivity check.",
                "Если статус вверху зелёный [Ring-0], активен прямой опрос MSR, SMBus SPD, APERF/MPERF и Super I/O. Без драйвера данные берутся безопасными Ring-3 API.",
                "When the top status is green [Ring-0], direct MSR, SMBus SPD, APERF/MPERF, and Super I/O probing are active."
            );

        case NavPage::CpuDetails:
            return pick(
                "ЦП (Процессор)", "CPU Details",
                "Архитектура, техпроцесс, наборы инструкций (AVX2/AVX-512/AES), кэш L1/L2/L3 и частоты по каждому потоку (P/E-Core).",
                "Architecture, process node, ISA extensions (AVX2/AVX-512/AES), L1/L2/L3 caches, and per-thread clocks (P/E-Core).",
                "Проверка поддержки инструкций для софта, диагностики троттлинга/парковки ядер и реальной частоты под нагрузкой.",
                "Verify instruction support, inspect core parking/throttling, and check effective per-thread boost clocks.",
                "Сравните частоты с подключённым [Ring-0] (точные счетчики APERF/MPERF) - именно они показывают эффективный буст ядер под нагрузкой.",
                "With [Ring-0] active, clocks use hardware APERF/MPERF counters for accurate effective boost speed per core."
            );

        case NavPage::CpuidInspector:
            return pick(
                "CPUID Инспектор", "CPUID Inspector",
                "Сырые листы и подлисты инструкции CPUID (EAX / EBX / ECX / EDX) в шестнадцатеричном виде с фильтром.",
                "Raw CPUID basic and extended leaves/subleaves (EAX / EBX / ECX / EDX) in hex with search filter.",
                "Низкоуровневый аудит аппаратных флагов ЦП, виртуализации и проверка эмуляции/гипервизора.",
                "Low-level CPU capability audit, virtualization flags inspection, and hypervisor/CPUID debugging.",
                "Используйте фильтр (например 0x1, 0x7, 0x80000001) для быстрого поиска конкретного листа CPUID.",
                "Use the filter box (e.g. 0x1, 0x7, 0x80000001) to jump directly to a specific CPUID leaf."
            );

        case NavPage::MotherboardBios:
            return pick(
                "Системная плата и BIOS", "Motherboard & BIOS",
                "Таблицы SMBIOS/DMI: производитель и модель платы, версия и дата BIOS, сокет, UUID системы и перечень слотов ОЗУ.",
                "SMBIOS/DMI tables: board vendor/model, BIOS version & release date, socket info, system UUID, and DIMM slot map.",
                "Подбор обновлений BIOS и драйверов чипсета, определение точной ревизии платы и свободных слотов памяти.",
                "Finding matching BIOS/chipset updates, verifying board revision, and checking free RAM slots.",
                "Сверяйте версию BIOS и дату релиза перед прошивкой; таблица слотов показывает занятые и пустые DIMM по версии прошивки.",
                "Check BIOS Version and Release Date before firmware updates; the memory array lists populated and empty slots."
            );

        case NavPage::MemoryAndSpd:
            return pick(
                "Память и SPD", "Memory & SPD",
                "Дамп SPD EEPROM планок ОЗУ (DDR4/DDR5, чипы, JEDEC и профили XMP/EXPO), тайминги IMC и контроллер SMBus.",
                "SMBus SPD EEPROM decode (DDR4/DDR5, manufacturer, JEDEC & XMP/EXPO profiles), IMC timings, and SMBus base.",
                "Проверка реальной частоты и таймингов (CL-tRCD-tRP-tRAS), подбор совместимой планки для апгрейда и контроль XMP/EXPO.",
                "Verify active DRAM frequency/timings, check XMP/EXPO activation, and match specs when upgrading RAM.",
                "Для прямого чтения EEPROM с шины SMBus и таймингов контроллера памяти IMC нужен активный драйвер [Ring-0].",
                "Direct SMBus SPD EEPROM probing and live IMC timing registers require the [Ring-0] driver."
            );

        case NavPage::AcpiTables:
            return pick(
                "ACPI и PCIe ECAM", "ACPI & PCIe ECAM",
                "Сигнатуры ACPI-таблиц прошивки (MCFG, MADT, FADT, DSDT и др.), число APIC и диапазоны MMIO PCIe ECAM.",
                "Firmware ACPI table signatures (MCFG, MADT, FADT, DSDT, etc.), APIC counts, and PCIe ECAM MMIO segments.",
                "Анализ аппаратной конфигурации прошивки, адресации PCIe Config Space и отладка ACPI/энергосбережения.",
                "Inspect firmware ACPI tables, PCIe ECAM MMIO base addresses, and platform power/APIC configuration.",
                "Сегменты MCFG (ECAM Base) используются для чтения расширенного пространства конфигурации PCIe (4 KB на функцию вместо 256 B).",
                "MCFG segments define physical MMIO bases used for extended 4 KB PCIe configuration space access."
            );

        case NavPage::GpuAndDisplay:
            return pick(
                "ГП и Мониторы (EDID)", "GPU & Displays (EDID)",
                "Адаптеры DXGI/NVAPI/ADL (VRAM, PCI ID, частоты ядра/памяти, температура) и EDID мониторов (диагональ, Гц, глубина цвета, HDR).",
                "GPU adapters (VRAM, PCI IDs, clocks, temp via NVAPI/ADL) and monitor EDID parameters (diagonal, native Hz, bit depth, HDR).",
                "Проверка честных характеристик матрицы, поддержки HDR/10-bit и диагностики нескольких видеокарт (iGPU + dGPU).",
                "Verify true panel specs, HDR/bit-depth support, and compare integrated vs discrete GPU memory/clocks.",
                "Если монитор показывает неверную герцовку или HDR \"No\", проверьте кабель (DP/HDMI) и режим в настройках дисплея Windows.",
                "If native refresh rate or HDR differs from expectations, verify DisplayPort/HDMI bandwidth and Windows HDR settings."
            );

        case NavPage::StorageSmart:
            return pick(
                "Диски и S.M.A.R.T.", "Storage & S.M.A.R.T.",
                "NVMe/SATA/USB-накопители, интерфейс, TRIM, температура, ресурс SSD (Wear %, TBW, Spare) и атрибуты ATA S.M.A.R.T.",
                "NVMe/SATA/USB drives, bus type, TRIM status, temperature, SSD health (Wear %, TBW, Spare), and ATA S.M.A.R.T. table.",
                "Ранняя диагностика износа SSD, перегрева дисков, ошибок чтения/переназначенных секторов перед потерей данных.",
                "Early detection of SSD wear, overheating, media errors, or reallocated sectors before drive failure.",
                "Критичные индикаторы для SSD/HDD: рост Media Errors / Reallocated Sectors, падение Available Spare ниже Threshold и высокая температура (>65 C).",
                "Watch out for rising Media Errors / Reallocated Sectors, Available Spare dropping near Threshold, or temperatures above 65 C."
            );

        case NavPage::PciDevices:
            return pick(
                "Устройства PCI / PCIe", "PCI / PCIe Devices",
                "Полный список устройств на шине PCI/PCIe с VID/DID, производителем, расположением (Bus:Dev:Fn), IRQ и памятью MMIO.",
                "Full PCI/PCIe device enumeration with Vendor/Device IDs, manufacturer, Bus/Slot location, IRQ lines, and MMIO ranges.",
                "Поиск неизвестных устройств (\"Unknown Device\" по VID:DID), проверка линий прерываний и топологии слотов.",
                "Identify unknown devices by VID:DID, inspect IRQ sharing, and audit motherboard PCIe topology.",
                "Используйте фильтр для поиска по VID/DID (например 8086, 10DE, 1022) или названию контроллера.",
                "Use the search box to filter devices by Vendor/Device ID (e.g. 8086, 10DE, 1022) or device description."
            );

        case NavPage::UsbDevices:
            return pick(
                "Устройства USB", "USB Devices",
                "Контроллеры, хабы и подключённые USB-устройства с VID/PID, номером порта, классом и реальной скоростью (USB 2.0/3.x).",
                "USB controllers, hubs, and connected peripherals with VID/PID, port index, device class, and negotiated speed.",
                "Проверка, в порт какой скорости реально включена флешка/камера/адаптер, и поиск конфликтов USB.",
                "Check negotiated USB 2.0 vs 3.x link speed for peripherals and diagnose hub/port issues.",
                "Если скоростная флешка или SSD работает как \"High-Speed\" (USB 2.0), попробуйте другой порт USB 3.x или кабель.",
                "If an external SSD negotiates only High-Speed (USB 2.0), try another SuperSpeed port or certified cable."
            );

        case NavPage::NetworkAdapters:
            return pick(
                "Сеть", "Network Adapters",
                "Физические и виртуальные сетевые интерфейсы, статус подключения (Up/Down), MAC-адрес, скорость линка Tx/Rx и IPv4/IPv6.",
                "Physical and virtual NICs, link status, MAC addresses, Tx/Rx link speeds, and assigned IPv4/IPv6 addresses.",
                "Проверка скорости Ethernet/Wi-Fi линка (100 Mbps vs 1/2.5 Gbps), локальных IP-адресов и состояния VPN/виртуальных адаптеров.",
                "Verify negotiated Ethernet/Wi-Fi link speed (100 Mbps vs 1/2.5 Gbps), local IPs, and VPN/virtual NICs.",
                "Для проверки реальной пропускной способности интернета, пинга и джиттера откройте тест \"Стабильность подключения к сети\".",
                "To measure actual internet throughput, latency, jitter, and packet loss, run the Network Speed & Stability benchmark."
            );

        case NavPage::SensorsLive:
            return pick(
                "Датчики (Live)", "Hardware Sensors (Live)",
                "Живые показатели температур, оборотов вентиляторов, напряжений/VID, токов, энергопотребления (RAPL), частот и загрузки (Min/Max/Avg).",
                "Live temperatures, fan RPMs, voltages/VID, currents, package power (RAPL), clocks, and load with Min/Max/Avg stats.",
                "Контроль перегрева и троттлинга, проверка кривых вентиляторов, просадок напряжений и TDP в простое и нагрузке.",
                "Monitor thermal throttling, fan curves, voltage stability, and real-time package power draw under load.",
                "При активном [Ring-0] добавляются по-ядерные DTS температуры, IA32_THERM_STATUS throttling, RAPL энергопотребление и чипы Super I/O.",
                "With [Ring-0] active, core DTS thermals, hardware throttling flags, RAPL power domains, and Super I/O sensors are unlocked."
            );

        case NavPage::SensorPanelDesigner:
            return pick(
                "SensorPanel & RemoteSensor", "SensorPanel & RemoteSensor",
                "Конструктор визуальной панели виджетов (текст, прогресс-бар, график, радиальный шкальный датчик) + встроенный HTTP-сервер.",
                "Visual SensorPanel widget designer (text, bar, sparkline, radial gauge) plus built-in RemoteSensor HTTP server.",
                "Вывод кастомной панели телеметрии на второй монитор или удалённый просмотр датчиков в браузере на телефоне/планшете.",
                "Build a custom monitoring dashboard for a secondary display or view live telemetry on a phone/tablet via browser.",
                "Включите HTTP RemoteSensor, чтобы открывать панель датчиков по локальной сети с любого устройства без установки клиентов.",
                "Start the HTTP RemoteSensor server to view live sensors and JSON telemetry from any browser on your LAN."
            );

        case NavPage::OsdAndTray:
            return pick(
                "OSD и системный трей", "OSD & System Tray",
                "Настройка плавающего окна OSD поверх всех окон, экспорта в Shared Memory / RTSS и иконок/подсказок в трее Windows.",
                "Always-on-top OSD overlay settings, Shared Memory / RTSS integration, and Windows system tray behavior.",
                "Компактный оверлей температур/FPS/загрузки во время работы или игр без переключения на окно программы.",
                "Keep key temperatures, clocks, and power metrics visible in a compact always-on-top OSD or tray tooltip.",
                "Shared Memory (vortex64_shm) и RTSS позволяют сторонним оверлеям и утилитам читать показания датчиков напрямую из памяти.",
                "Shared Memory and RTSS bridge expose live Vortex64 sensor values to external overlays and monitoring tools."
            );

        case NavPage::SensorAlerts:
            return pick(
                "Оповещения (Alerts)", "Sensor Alerts",
                "Правила порогового срабатывания для любого датчика (> или <), звуковой сигнал, уведомление в трее и запуск внешней команды.",
                "Threshold rules for any sensor (> or <), audible alarm, tray balloon alert, and external command execution.",
                "Автоматическая защита от перегрева ЦП/ГП, остановки кулера или критического разряда батареи.",
                "Automated warning and action triggers on overheating, fan stall, or low battery events.",
                "Задайте порог чуть ниже критического (например 90 C для ЦП), чтобы получать предупреждение до аварийного троттлинга.",
                "Set temperature thresholds slightly below TjMax (e.g. 90 C) to receive alerts before severe thermal throttling."
            );

        case NavPage::AuditOsBattery:
            return pick(
                "ОС и Батарея", "OS & Battery",
                "Версия и сборка Windows, архитектура, дата установки, live-время работы (Uptime) и детальная диагностика аккумуляторов.",
                "Windows edition/build, architecture, install date, real-time Uptime counter, and detailed battery health telemetry.",
                "Проверка свежести системы и аптайма, а на ноутбуках - степени износа батареи (Wear %), циклов и мощности зарядки.",
                "Check Windows build and uptime, and on laptops inspect battery Wear %, cycle count, capacity, and charge rate.",
                "Степень износа (Wear Level) выше 20-30% означает заметную потерю автономности по сравнению с паспортной ёмкостью.",
                "On laptops, a Wear Level above 20-30% indicates significant battery capacity degradation versus factory design."
            );

        case NavPage::AuditProcesses:
            return pick(
                "Процессы", "Processes",
                "Все запущенные процессы Windows с PID/PPID, разрядностью (x64/WOW64), числом потоков, памятью Working Set и путём к EXE.",
                "Running Windows processes with PID/PPID, architecture (x64/WOW64), thread count, Working Set RAM, and image path.",
                "Поиск прожорливых приложений, 32-битных процессов и проверка подозрительных бинарников по пути запуска.",
                "Spot high memory consumers, check 32-bit vs 64-bit processes, and verify executable launch paths.",
                "Фильтр сверху мгновенно ищет по имени процесса или пути; нажмите \"Обновить аудит\" для свежего снимка.",
                "Use the top filter to search by process name or path; click Refresh Audit to capture a fresh process snapshot."
            );

        case NavPage::AuditServicesDrivers:
            return pick(
                "Службы и Драйверы", "Services & Drivers",
                "Полный реестр Windows Services и kernel/FS драйверов (.sys) со статусом (Running/Stopped), типом запуска и путём.",
                "Full inventory of Windows Services and kernel/FS drivers (.sys) with state, start type, and binary path.",
                "Диагностика загруженных сторонних драйверов ядра (античиты, мониторы железа) и отладка служб автозапуска.",
                "Audit loaded kernel drivers (anti-cheats, hardware utilities) and troubleshoot service startup states.",
                "Здесь также можно убедиться, что сервис HwAccessDriver (hwaccess.sys) имеет статус Running при работе в режиме [Ring-0].",
                "You can verify here that the HwAccessDriver kernel service is Running alongside active [Ring-0] telemetry."
            );

        case NavPage::AuditStartup:
            return pick(
                "Автозагрузка", "Startup Items",
                "Записи автозапуска из реестра (HKCU/HKLM Run), папок Startup и Планировщика заданий Windows (Task Scheduler).",
                "Startup entries aggregated from Registry Run keys (HKCU/HKLM), Startup folders, and Windows Task Scheduler.",
                "Поиск программ, тормозящих старт Windows, и аудит скрытых задач планировщика.",
                "Identify applications slowing down Windows boot and audit scheduled background tasks.",
                "Регулярно проверяйте вкладку на наличие лишних апдейтеров или неизвестных скриптов в Планировщике заданий.",
                "Review Task Scheduler entries in addition to Registry Run keys when hunting hidden background launchers."
            );

        case NavPage::AuditProgramsUpdates:
            return pick(
                "Программы и Обновления", "Programs & Windows Updates",
                "Установленное ПО (версия, издатель, дата установки) и журнал установленных обновлений Windows (Hotfix KB).",
                "Installed applications (version, publisher, install date) and Windows Update Hotfix history (KB numbers).",
                "Инвентаризация установленного софта и проверка наличия актуальных патчей безопасности Windows.",
                "Software inventory tracking and auditing installed Windows security hotfixes (KB updates).",
                "Используйте фильтр для быстрого поиска конкретного KB-обновления или установленной программы.",
                "Use the filter box to check whether a specific KB hotfix or software version is installed."
            );

        case NavPage::AuditEnvCerts:
            return pick(
                "Среда и Сертификаты", "Env Vars & Certificates",
                "Переменные окружения (System / User / Process) и установленные сертификаты хранилищ Root, My, TrustedPublisher.",
                "Environment variables (System / User / Process) and X.509 certificates from Root, My, and TrustedPublisher stores.",
                "Отладка PATH/SDK переменных и проверка доверенных корневых сертификатов (в т.ч. сертификата тестовой подписи драйвера).",
                "Debug PATH/toolchain environment variables and inspect trusted Root/TrustedPublisher certificates.",
                "Здесь же можно проверить наличие сертификата \"Vortex64 Test Driver Signing\" в хранилищах Root и TrustedPublisher.",
                "Verify developer/test-signing certificates (such as Vortex64 Test Driver Signing) in Root & TrustedPublisher."
            );

        case NavPage::AuditSecurity:
            return pick(
                "Безопасность (UAC / Defender / BitLocker)", "Security Audit",
                "Состояние UAC, Windows Defender, профилей Брандмауэра, UEFI Secure Boot, режима Test Signing и шифрования томов BitLocker.",
                "Status of UAC, Windows Defender, Firewall profiles, UEFI Secure Boot, Test Signing mode, and BitLocker volumes.",
                "Комплексная проверка защищённости ОС и причин блокировки драйверов/шифрования дисков.",
                "Security posture check across Defender, Firewall, Secure Boot, Test Signing, and BitLocker encryption.",
                "Если Test Signing активен для разработки hwaccess.sys, вы всегда можете выключить его командой bcdedit /set testsigning off (и перезагрузиться).",
                "Test Signing mode is shown here explicitly; once finished testing unsigned/test-signed drivers, it can be toggled via bcdedit."
            );

        case NavPage::BenchCacheMemory:
            return pick(
                "Тест Кэша и Памяти", "Cache & Memory Benchmark",
                "Замер пропускной способности Read / Write / Copy (MB/s) и латентности (ns) для L1, L2, L3 кэша и ОЗУ (RAM).",
                "Bandwidth (Read / Write / Copy MB/s) and pointer-chasing latency (ns) across L1, L2, L3 caches and RAM.",
                "Проверка реальной скорости подсистемы памяти, эффекта разгона ОЗУ, двухканального режима и XMP/EXPO.",
                "Evaluate dual/quad-channel bandwidth, overclocking gains, and RAM latency reduction from XMP/EXPO.",
                "Если скорость RAM вдвое ниже нормы для DDR4/DDR5, проверьте, включён ли XMP/EXPO и стоят ли планки в слотах A2/B2 (Dual Channel).",
                "If RAM bandwidth is half of rated specs, confirm Dual Channel slot placement and XMP/EXPO activation in BIOS."
            );

        case NavPage::BenchCpuFpu:
            return pick(
                "Тесты ЦП и FPU", "CPU & FPU Benchmarks",
                "8 тестов производительности: CPU Queen, ZLib, AES-NI, SHA3 (Keccak) и FPU Julia (FP32), Mandel (FP64), SinJulia (FP80), Ray-Trace.",
                "8 compute suites: CPU Queen, ZLib, AES-NI, SHA3 (Keccak) plus FPU Julia (FP32), Mandel (FP64), SinJulia (FP80), Ray-Trace.",
                "Оценка целочисленной, криптографической и вещественной производительности всех ядер ЦП и сравнение после андервольтинга/разгона.",
                "Measure integer, crypto, and floating-point throughput across all cores to validate tuning or OC stability.",
                "Во время прогона следите за температурами и троттлингом на вкладке датчиков - FPU Mandel и Ray-Trace сильно нагружают AVX/FMA блоки.",
                "Watch CPU temperatures during FPU Mandel/SinJulia/Ray-Trace, as they heavily exercise vector and x87 execution units."
            );

        case NavPage::BenchGpgpu:
            return pick(
                "GPGPU Benchmark", "GPGPU Benchmark",
                "Производительность видеокарты через OpenCL (или D3D11 Compute fallback): Host<->Device/Copy GB/s и FP32 / FP64 GFLOPS, INT32 GIOPS.",
                "GPU compute benchmark via OpenCL (or D3D11 Compute fallback): PCIe Host<->Device GB/s, FP32/FP64 GFLOPS, INT32 GIOPS.",
                "Проверка пропускной способности шины PCIe до ГП и вычислительной мощности шейдерных ядер.",
                "Validate PCIe transfer bandwidth and raw FP32/FP64/INT32 compute throughput on discrete and integrated GPUs.",
                "Для полного теста OpenCL (включая PCIe Copy и FP64) убедитесь, что установлены актуальные драйверы NVIDIA/AMD/Intel с OpenCL ICD.",
                "Install vendor GPU drivers with OpenCL ICD for full Host<->Device PCIe bandwidth and FP64/INT32 coverage."
            );

        case NavPage::BenchDisk:
            return pick(
                "Тест дисков", "Disk Benchmark",
                "Небуферизованные (Direct I/O) замеры: Linear Read/Write (MB/s), Random 4K Read/Write (IOPS) и среднее время доступа (ms).",
                "Unbuffered (FILE_FLAG_NO_BUFFERING) Linear Read/Write (MB/s), Random 4K Read/Write (IOPS), and Access Time (ms).",
                "Оценка реальной скорости SSD/HDD без влияния системного кэша ОС (используется безопасный временный файл).",
                "Benchmark real NVMe/SATA/HDD throughput and 4K IOPS bypassing OS page cache using a safe temporary file.",
                "Тест безопасен для данных на диске - создаётся и автоматически удаляется временный файл, а флаг NO_BUFFERING исключает кэширование в ОЗУ.",
                "This test is non-destructive: it uses a temporary file deleted on completion and bypasses Windows RAM file caching."
            );

        case NavPage::BenchNetwork:
            return pick(
                "Стабильность подключения к сети", "Network Speed & Stability",
                "Скорость интернета (Download/Upload Mbps и MB/s), ICMP Ping (Min/Avg/Max), Jitter, потери пакетов, шлюз, DNS, TTFB и live-график.",
                "Internet Download/Upload (Mbps & MB/s), ICMP Ping (Min/Avg/Max), Jitter, Packet Loss, Gateway, DNS, TTFB, and live chart.",
                "Проверка тарифа провайдера, поиск микро-обрывов Wi-Fi/кабеля (Packet Loss) и скачков пинга для игр и созвонов.",
                "Verify ISP speed, detect Wi-Fi/cable packet drops, and diagnose ping spikes or jitter for gaming and calls.",
                "Для стабильного соединения в играх и видеозвонках норма: Packet Loss = 0%, Jitter < 5 ms; при потерях сравните пинг до 1.1.1.1 с пингом до роутера.",
                "Healthy real-time connections maintain 0% Packet Loss and <5 ms Jitter; compare ISP ping vs local Gateway to isolate Wi-Fi issues."
            );

        case NavPage::StabilityStress:
            return pick(
                "Тест стабильности системы", "System Stability Test",
                "Независимые стресс-нагрузки на CPU, FPU (AVX2+FMA), Cache, RAM, Disk и GPU (D3D11) с live-графиками температур/частот и флагом троттлинга.",
                "Independent stress loads for CPU, FPU (AVX2+FMA), Cache, RAM, Disk, and GPU with live thermals/clocks and throttling detection.",
                "Проверка системы охлаждения, БП и стабильности разгона/андервольтинга под длительной комплексной нагрузкой.",
                "Validate cooling capacity, PSU delivery, and overclock/undervolt stability under sustained multi-subsystem load.",
                "Начинайте с CPU+FPU на 5-10 минут и следите за индикатором \"Throttling\" и графиком температур внизу. Для максимального прогрева добавьте Stress GPU.",
                "Start with CPU+FPU for 5-10 minutes while watching the Throttling indicator and temperature graphs; enable Stress GPU for full system heat load."
            );

        case NavPage::MonitorDiagnostics:
            return pick(
                "Диагностика монитора", "Monitor Diagnostics",
                "11 полноэкранных эталонных паттернов: заливки (RGB/White/Black/CMYK), сетка геометрии, 256-ступенчатые градиенты и движущийся тест шлейфов.",
                "11 fullscreen test patterns: solid RGB/White/Black/CMYK, alignment grid, 256-step gradients, and moving ghosting check.",
                "Поиск битых/залипших пикселей, засветки матрицы, бандинга цветов и шлейфов овердрайва (Ghosting) при покупке или настройке монитора.",
                "Inspect dead/stuck pixels, backlight bleed, color banding, geometry sharpness, and overdrive ghosting.",
                "Управление в полноэкранном режиме: ЛКМ / Space / Стрелки - следующий или предыдущий паттерн; ПКМ или ESC - выход обратно в окно.",
                "Fullscreen controls: Left-Click / Space / Arrows cycle patterns; Right-Click or ESC restores the application window."
            );

        case NavPage::ReportWizard:
            return pick(
                "Мастер отчётов", "Report Wizard",
                "Конструктор экспорта всей собранной диагностики (железо, датчики, ПО, безопасность, тесты) в форматы HTML, TXT, XML, CSV и INI.",
                "Export builder for collected hardware, sensors, software, security, and benchmark data in HTML, TXT, XML, CSV, and INI.",
                "Формирование подробного отчёта для техподдержки, хранения конфигурации или автоматизированного сбора через CLI (--silent).",
                "Generate shareable diagnostic reports for support, baseline archiving, or automated fleet audits via silent CLI.",
                "Для максимальной полноты перед генерацией откройте вкладки нужных бенчмарков и прогоните их - результаты попадут в секцию Benchmarks.",
                "Run any desired Phase 5/Network benchmarks beforehand if you want their scores included inside the exported report."
            );

        case NavPage::Roadmap:
            return pick(
                "Этапы разработки", "Implementation Roadmap",
                "Сводный статус готовности всех 6 этапов архитектуры Vortex64 (Ring-0 драйвер, детекторы, датчики, аудит, тесты, отчёты).",
                "Implementation checklist across all 6 Vortex64 architecture phases (driver, detection, sensors, audit, benchmarks, reports).",
                "Справочная страница о реализованных подсистемах и возможностях приложения.",
                "Reference overview of implemented Vortex64 subsystems and architectural milestones.",
                "Все 6 базовых этапов и сетевой тест стабильности успешно реализованы и покрыты модульными автотестами.",
                "All 6 core phases plus the network stability suite are complete and covered by automated unit tests."
            );
    }

    return pick("Vortex64", "Vortex64", "", "", "", "", "", "");
}

} // namespace vortex64
