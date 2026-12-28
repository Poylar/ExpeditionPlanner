## 0.8.3

- Исправлено: когда заряды уже стояли, плагин мог посоветовать рецепты рун хуже прежних, хотя заряды накрывали те же ремнанты. Теперь рецепты для них перебираются так же, как до расстановки, и совет от самих зарядов не ухудшается.
- Если до ремнанта достаёт более ранний заряд цепочки, план считает, что он сработает от него, как в игре. Раньше он мог приписать ремнант к последнему заряду.

---

- Fixed: with charges already placed, the plugin could advise worse recipes than before, though the charges reached the same remnants. Their recipes are now searched as they are before placing, so placing the charges does not make the advice worse.
- A remnant that an earlier charge of the chain reaches is planned to go off with that one, as in the game. Before, it could be counted for the last charge.
