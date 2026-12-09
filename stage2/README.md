# Етап 2. Власний драйвер MUSBSerWdf.sys (KMDF)

Новий драйвер замість MUSBSer.sys 2013 року. Написаний з нуля на KMDF, бо вихідного коду старого немає. Поведінку відтворено за рядками налагодження зі старого .sys: interface MI_06 працює як пара bulk-пайпів (IN/OUT), а Windows бачить його як звичайний COM-порт.

## Що вміє
- Шукає bulk IN і bulk OUT на MI_06 сам, тож точні номери endpoint-ів знати не потрібно.
- Безперервне читання з пристрою в буфер на 64 КБ, тому дані не губляться, навіть коли порт ніхто не читає.
- COM-порт з номером від Windows (COMx), запис у `SERIALCOMM`, тож порт видно в PuTTY, Termite, Arduino IDE тощо.
- Serial IOCTL для Win32 COMM API: SetCommState/Timeouts, WaitCommEvent, PurgeComm, ClearCommError, DTR/RTS.
- Таймаути читання як у стандартному serial.sys (interval, total, "повернути одразу").
- Якщо інтерфейс виявиться CDC (клас 02), додатково надсилає CDC-запити SET_LINE_CODING / SET_CONTROL_LINE_STATE.
- Написаний з урахуванням вимог "Цілісності пам'яті" (HVCI): NX-пам'ять, без застарілих API. Остаточно це перевіримо на вашому ПК.

## Що потрібно встановити
- **EWDK** (Enterprise WDK): один ISO-образ від Microsoft з компілятором, WDK і msbuild. Visual Studio не потрібна. Шукайте "Download the Enterprise WDK" на learn.microsoft.com.
- Код можна редагувати у VS Code. Code::Blocks для драйверів ядра не підходить, бо не має WDK-інструментів.

## Збирання
1. Змонтуйте ISO EWDK (подвійний клік), запустіть з нього `LaunchBuildEnv.cmd`.
2. У цьому вікні:
   ```
   cd /d <шлях>\marvell-win11\stage2
   build.cmd
   ```
   Результат з'явиться в теці `package\` (MUSBSerWdf.sys, .inf, .cat).

## Встановлення (тестовий підпис)
Власний .sys без підпису Microsoft Windows 11 завантажує лише в тестовому режимі.
1. Вимкніть **Secure Boot** у BIOS/UEFI (інакше тестовий режим не ввімкнеться).
2. PowerShell від адміністратора в `stage2`:
   ```
   powershell -ExecutionPolicy Bypass -File .\sign_and_install.ps1 -EnableTestMode
   ```
   Перезавантажтеся, потім запустіть ще раз без ключа:
   ```
   powershell -ExecutionPolicy Bypass -File .\sign_and_install.ps1
   ```
3. Перепідключіть пристрій. Має з'явитися "Marvell Serial Port (MI_06) (COMx)".

Відкат: `uninstall.ps1 -DisableTestMode`.

## Налагодження
Драйвер пише журнал через DbgPrint: номери інтерфейсів, клас, endpoint-и, помилки. Подивитися можна через **DebugView** (Sysinternals): Capture -> Capture Kernel, і увімкнути Verbose:
```
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Debug Print Filter" /v IHVDRIVER /t REG_DWORD /d 0xF /f
```
(після цього перезавантаження).

## Без тестового режиму (пізніший етап)
Щоб драйвер ставився на будь-якому ПК з Secure Boot, потрібен EV-сертифікат підпису коду і "attestation signing" у Microsoft Partner Center. Це платно і робиться на останньому етапі, коли драйвер уже перевірено.
