# Expedition Planner

Плагин для [POE2Fixer](https://github.com/POEFixer) (Path of Exile 2). Планирует цепочку зарядов в экспедиции так, чтобы лучшие руны достались как можно большему числу монстров.

*Plugin for POE2Fixer. Plans the explosive chain of an Expedition so that the best runes reach as many monsters as possible. English and Russian interface.*

## Установка / Install

1. POE2Fixer → **Plugins → Plugin Manager → Add from GitHub**.
2. Вставьте адрес / paste the address: `https://github.com/Poylar/ExpeditionPlanner`

Новые версии появляются там же; настройки при обновлении сохраняются. *Updates arrive in the Plugin Manager; settings are kept.*

Вручную: распакуйте `ExpeditionPlanner.zip` из [последнего релиза](https://github.com/Poylar/ExpeditionPlanner/releases/latest) в папку POE2Fixer. *Manually: extract the zip into the POE2Fixer folder.*

## Что умеет

- **Окно плана:** порядок ремнантов, рецепт для каждого и руны, которые он передаёт дальше.
- **Маршрут:** цепочка на карте, кольцо на земле там, куда ставить следующий заряд. Провод ведётся в обход препятствий, ловушки с виспами не задеваются.
- **Переролл:** рецепт перероленного ремнанта читается из игры; плагин подсказывает, что стоит переролить.
- **Окно выбора рун:** нужная строка отмечается стрелками по бокам.
- **Настройки:** тиры рун и их вес, цвет маршрута, поправки к длине звена и радиусу.

*The plan window lists the remnants in order with the recipe to take and the runes it passes on; the route is drawn on the map and the next charge on the ground; rerolled recipes are read from the game; rune tiers and their weights can be changed.*

## Что стоит знать

- План оценивает руны по тирам из настроек, а не по реальной добыче.
- Длина звена и радиус взрыва измерены в логбуках. Для обычных карт точный предел не измерен, в настройках есть поправки.
- Плагин только читает то, что уже загрузил клиент игры. К серверам игры он не обращается и ничего не нажимает.

*Runes are weighed by the tiers in the settings, not by measured loot. Link and radius were measured in logbooks; on ordinary maps the exact limits are not known. The plugin only reads what the game client has loaded: it contacts no server and clicks nothing.*

Если план неверный, приложите к [issue](https://github.com/Poylar/ExpeditionPlanner/issues) файл `Plugins\ExpeditionPlanner\config\planner.log`. *If a plan is wrong, attach that file to an issue.*

## Сборка / Build

Нужны Visual Studio 2022 (C++) и Node.js:

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1
```

Скрипт скачивает SDK из репозиториев POEFixer, запускает тесты и собирает `x64\ExpeditionPlanner.zip`. Релиз выходит сам после отправки тега `vX.Y.Z`, совпадающего с версией в `ExpeditionPlanner.cpp`.

SDK и Dear ImGui принадлежат их авторам и в этот репозиторий не входят.
