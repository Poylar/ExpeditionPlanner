## 0.6.0

- План строится намного быстрее: расчёт идёт в отдельном потоке и не ждёт кадров игры. На большом логбуке вместо 8-14 секунд должно уходить 1-2.
- Рамка в окне выбора рун больше не ждёт окончания расчёта и чаще обновляется.
- Рецепты ремнантов после переролла читаются чаще.

---

- The plan is ready much sooner: the search runs on a thread of its own instead of a slice of each frame. A large logbook should take 1-2 seconds instead of 8-14.
- The frame in the game's recipe window no longer waits for the search, and follows changes sooner.
- Remnant recipes are read again more often after a reroll.
