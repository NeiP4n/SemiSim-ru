# SS-01: независимая проверка Windows

Ветка содержит исходный код, а не новый релиз setup.exe. Не используйте
сохранённый в master бинарник для проверки SS-01. Сборка без реальной игры:

    x86_64-w64-mingw32-gcc -Wall -Wextra -Werror -mwindows -O2 -static -o setup-ss01.exe src/setup.c -ladvapi32 -lshell32 -lole32

Проверять в одноразовой Windows VM без реальных установок Steam/SemiSim.
Создайте тестовые каталоги с пустыми синтетическими маркерами, не используйте
игровые файлы. Например, в PowerShell:

    $root = Join-Path ([System.IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString())
    $installer = Join-Path $root 'Установщик с пробелами'
    $homeDir = Join-Path $root 'Профиль теста'
    $steam = Join-Path $root 'Steam test'
    $extra = Join-Path $root 'Библиотека с пробелами'
    New-Item -ItemType Directory -Path $installer,$homeDir,$steam,$extra | Out-Null
    Copy-Item .\setup-ss01.exe $installer
    New-Item -ItemType Directory (Join-Path $installer 'payload') | Out-Null
    Set-Content -NoNewline (Join-Path $installer 'payload\ru-patch.jar') 'fake patch'

    function New-FakeGame([string] $gamePath, [string] $layout = 'app') {
        $app = Join-Path $gamePath $layout
        New-Item -ItemType Directory -Path $app -Force | Out-Null
        Set-Content -NoNewline (Join-Path $app 'SemiSim-2.2.1.jar') 'fake original'
        Set-Content (Join-Path $app 'SemiSim.cfg') 'app.classpath=$APPDIR\SemiSim-2.2.1.jar'
        Set-Content (Join-Path $app '.jpackage.xml') '<app-version>2.2.1</app-version>'
    }
    function Get-TestSnapshot {
        Get-ChildItem $root -Recurse -File | Sort-Object FullName |
            Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash
    }

    $env:USERPROFILE = $homeDir
    $env:ProgramFiles = $steam
    ${env:ProgramFiles(x86)} = $steam
    $exe = Join-Path $installer 'setup-ss01.exe'

1. Без копий игры: запустить `Start-Process $exe -Wait`. Должен открыться
   диалог выбора папки. Отмена или выбор папки без JAR/CFG, затем отмена:
   сравнение снимков `Compare-Object $before (Get-TestSnapshot) -Property Path,Hash`
   после `$before = Get-TestSnapshot` не выдаёт отличий.
2. Создать `$first = Join-Path $installer 'Первая копия'` и
   `$second = Join-Path $homeDir 'Вторая копия'`; вызвать New-FakeGame для
   обеих (для второй передать второй аргумент `lib\app`, чтобы проверить Linux layout). Запустить и выбрать «Нет» у первой, «Да» у второй. На финальном
   подтверждении нажать «Отмена»: ни один файл не изменён. Повторить,
   согласиться: меняются только выбранные CFG и ru-patch.jar, первый
   оригинал и обе копии JAR не меняются.
3. Для Steam: создать `$steamBase = Join-Path $steam 'Steam'`,
   `$third = Join-Path $extra 'steamapps\common\SemiSim'`, вызвать New-FakeGame
   для третьей копии. Создать каталог `$steamBase\steamapps`, затем файл `$steamBase\steamapps\libraryfolders.vdf`
   с блоком `"libraryfolders" { "0" { "path" "<путь $extra>" } }` (в VDF
   записать обратные косые черты удвоенными). Должна быть найдена и третья
   копия, ровно один раз; отказаться от остальных и подтвердить её.
4. Ручной выбор произвольной отдельной папки с пробелами и кириллицей:
   пройти все автоматически найденные копии кнопкой «Нет» до диалога,
   выбрать новый тестовый каталог, подтвердить; проверить CFG и patch.
5. Явный аргумент с кириллицей и пробелами (`& $exe "$second"`):
   должен выбрать именно её и дождаться подтверждения. Аргумент с
   несуществующим путём или неверным CFG: сообщение об ошибке,
   контрольные снимки не изменились.
6. До установки в Windows-копии создать старый `$first\ru-patch.jar`
   с произвольным текстом. CFG его не ссылается. Установщик должен предложить
   установку, не откат, и создать новый patch в `$first\app`; старый корневой
   файл оставить неизменным. Повторный запуск: отменить откат; снимки не
   изменились. Подтвердить откат: весь исходный снимок восстановлен.
7. Проверить обе формы записи classpath (с `/` и `\`) и обе схемы каталогов.
   Два layout с признаками игры в одной папке должны быть заблокированы.

Локальные автоматизированные тесты Linux:
`python3 -m unittest discover -s tests -v`. Они используют встроенный
синтетический payload, не обращаются к установленной игре и проверяют
содержимое всех файлов/каталогов до и после выбора и отмены.

Успешная кросс-компиляция PE32/PE32+ не равна выполнению этих проверок.
Результаты Windows и независимую приёмку следует зафиксировать отдельно.
