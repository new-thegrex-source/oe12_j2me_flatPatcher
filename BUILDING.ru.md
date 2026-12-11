# Патчеры Orcs & Elves для Visual Studio 2022

Откройте `FlatsPatchers.sln` в Visual Studio 2022 с компонентом «Разработка классических приложений на C++», набором инструментов v143 и Windows SDK. В решении два проекта на C++17 с нативным окном Windows. Конфигурация `Release | x64` создаёт `OE1FlatsPatcher.exe` и `OE2FlatsPatcher.exe` в `bin/x64/Release`. Эти программы работают без установки Python и Java.

- **OE1** принимает JAR первой части и `orcsandelves.bar` из BREW. Вместо BAR можно указать `ftexels.bin`, собранный из ресурсов OE1. В этом режиме текстуры окрашиваются по цветам карты J2ME.
- **OE2** принимает JAR второй части и `ftexels.bin` из BREW. Дополнительный `orcsandelves2.bar` даёт оригинальные палитры и раскладку текстур.

Каждый патчер создаёт новую пару JAR и JAD. Если у копии есть исходный JAD, выберите его в окне. Файл с тем же именем рядом с исходным JAR подхватывается автоматически. Поддержка JAR проверяется по отпечатку класса рендера. Патчеры отклоняют подписанные комплекты и неизвестные варианты рендера.

## Командная строка

```powershell
.\bin\x64\Release\OE1FlatsPatcher.exe game.jar output.jar --bar orcsandelves.bar
.\bin\x64\Release\OE1FlatsPatcher.exe game.jar output.jar --ftexels ftexels.bin
.\bin\x64\Release\OE2FlatsPatcher.exe game.jar ftexels.bin output.jar --bar orcsandelves2.bar
```

Оба приложения принимают `--jad original.jad`. Вызов без аргументов открывает окно.

## Модуль для телефона

В `renderer` находятся исходники и предварительно проверенные CLDC-классы `OeTexturedFlats.class` для обеих игр. Visual Studio встраивает нужный класс в EXE как ресурс. При патчинге этот класс добавляется в выходной JAR. Код самого патчера, включая окно, обработку ZIP/BAR и врезку в рендерер игры, находится в `src`.

Для изменения Java-модуля пересоберите соответствующий класс JDK 6 и предверификатором Java ME SDK 3.0. Для обычной сборки EXE эти инструменты не нужны. В `third_party/miniz.h` сохранены уведомления об авторских правах и условия библиотеки miniz.
