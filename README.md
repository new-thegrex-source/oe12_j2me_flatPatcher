# Orcs & Elves Flat Patcher

One Windows patcher for textured floors and ceilings in the Java ME versions of Orcs & Elves and Orcs & Elves II. Supply the original game JAR and the matching BREW BAR from your own copies.

## Use

1. Extract the release ZIP. Put the matching BREW BAR next to `FlatsPatcher.exe`.
2. Drag a JAR onto the executable to write `<name>_textured.jar` and its matching JAD in the patcher folder. Or start the executable, select a JAR, then save next to the source, next to the patcher, or to a path you choose.
3. If the patcher cannot find a matching BAR next to its executable, select one in the file dialog.

The patcher detects the game from the JAR. It writes a separate JAR and JAD and checks for an existing destination. A BAR supplies the floor and ceiling resources directly.

## Build

Open [FlatsPatchers.sln](FlatsPatchers.sln) in Visual Studio 2022 with the **Desktop development with C++** workload and the Windows SDK. **Release | x64** builds `bin/x64/Release/FlatsPatcher.exe`. The project embeds both Java ME renderer modules from [renderer](renderer).

[Инструкция по сборке и командной строке](BUILDING.ru.md)