# oe12_j2me_flatPatcher
Bring Floor and Cell Textures to your own legally owned copy of J2me's Orcs &amp; Elves I and II!

## Build

Open [FlatsPatchers.sln](FlatsPatchers.sln) in Visual Studio 2022 with the **Desktop development with C++** workload and a Windows SDK. Build **Release | x64** to produce the two Windows executables in bin/x64/Release.

- **OE1FlatsPatcher** takes a Java ME JAR plus the first game's BREW BAR. An extracted OE1 ftexels.bin can also be used for textures tinted to match the J2ME maps.
- **OE2FlatsPatcher** takes a Java ME JAR and a BREW ftexels.bin. The BREW BAR is optional and supplies the original colors and tile assignments.

Run either executable with no arguments to open its window. Each patcher writes a separate JAR and JAD. Supply your own game and BREW resources. The repository includes the authored Java ME renderer classes embedded at build time.

[Инструкция по сборке и командной строке](BUILDING.ru.md)
