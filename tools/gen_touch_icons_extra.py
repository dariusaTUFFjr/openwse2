#!/usr/bin/env python3
"""Generates the extra touch-control icons from one table.

Each icon is defined once here, as simple pen steps in [-1, 1] (y down), and this writes:
  engine/include/wse/platform/touch_icons_extra.h   (in-game Vulkan overlay)
  android/app/src/main/kotlin/org/wse2/android/launcher/TouchIconsExtra.kt   (Controls Editor)
  android/app/src/main/res/values*/strings_touch_icons_extra.xml   (labels, 8 languages)

Pen steps (numbers are floats):
  L x0 y0 x1 y1 [w]       line, w = width scale (default 1)
  T x0 y0 x1 y1 x2 y2     filled triangle
  R x0 y0 x1 y1           filled rectangle
  D x y r                 filled dot
  O x y r [w]             ring
  A x y r deg0 deg1 [w]   arc, degrees clockwise from 3 o'clock
  C x y dx dy s           chevron pointing (dx, dy)

Run: python tools/gen_touch_icons_extra.py   (then build; the files it writes are committed)
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LANGS = ["values", "values-de", "values-es", "values-ja", "values-pt", "values-pt-rBR", "values-ru", "values-zh-rCN"]

CATEGORIES = {
    "SHINOBI": ("icon_cat_shinobi", ["Shinobi", "Shinobi", "Shinobi", "忍者", "Shinobi", "Shinobi", "Синоби", "忍者"]),
    "MORE": ("icon_cat_more", ["More", "Weitere", "Más", "その他", "Mais", "Mais", "Ещё", "更多"]),
}

# key, category, [en, de, es, ja, pt, pt-BR, ru, zh], steps
ICONS: list[tuple[str, str, list[str], str]] = [
    # --- Age of Shinobi and other ninja / Japan modules ---
    ("shuriken", "SHINOBI", ["Shuriken", "Shuriken", "Shuriken", "手裏剣", "Shuriken", "Shuriken", "Сюрикен", "手里剑"],
     "T 0 -0.8 0.16 -0.16 -0.16 -0.16; T 0.8 0 0.16 0.16 0.16 -0.16; T 0 0.8 -0.16 0.16 0.16 0.16; T -0.8 0 -0.16 -0.16 -0.16 0.16; O 0 0 0.16 0.8"),
    ("kunai", "SHINOBI", ["Kunai", "Kunai", "Kunai", "苦無", "Kunai", "Kunai", "Кунай", "苦无"],
     "T 0.7 -0.7 0.18 -0.02 0.02 -0.18; L 0.1 -0.1 -0.42 0.42 1.1; O -0.56 0.56 0.14 0.9"),
    ("katana", "SHINOBI", ["Katana", "Katana", "Katana", "刀", "Katana", "Katana", "Катана", "武士刀"],
     "A -0.2 0.9 1.3 -88 -38 1.2; L -0.38 0.22 -0.16 0.44 1.2; L -0.3 0.36 -0.62 0.68 1.4"),
    ("smoke_bomb", "SHINOBI", ["Smoke bomb", "Rauchbombe", "Bomba de humo", "煙玉", "Bomba de fumo", "Bomba de fumaça", "Дымовая бомба", "烟雾弹"],
     "D -0.1 0.3 0.36; L 0.12 -0.02 0.3 -0.3 0.9; O 0.4 -0.48 0.16 0.8; O 0 -0.62 0.12 0.8; O 0.62 -0.2 0.1 0.8"),
    ("chakra", "SHINOBI", ["Chakra", "Chakra", "Chakra", "チャクラ", "Chakra", "Chakra", "Чакра", "查克拉"],
     "A 0 0 0.66 0 270 1; A 0 0 0.44 90 360 1; A 0 0 0.22 180 450 1; D 0 0 0.08"),
    ("hand_seal", "SHINOBI", ["Hand seal", "Fingerzeichen", "Sello de manos", "印", "Selo de mão", "Selo de mão", "Печать рук", "结印"],
     "L -0.16 0.7 -0.16 -0.5 1.2; L 0.16 0.7 0.16 -0.5 1.2; L -0.16 -0.5 0 -0.74 1; L 0.16 -0.5 0 -0.74 1; L -0.5 0.1 -0.16 0.1; L 0.5 0.1 0.16 0.1"),
    ("ninja_scroll", "SHINOBI", ["Secret scroll", "Geheimrolle", "Pergamino secreto", "巻物", "Pergaminho secreto", "Pergaminho secreto", "Тайный свиток", "秘卷"],
     "R -0.5 -0.34 0.5 0.34; O -0.6 0 0.22 0.9; O 0.6 0 0.22 0.9; L -0.2 0 0.2 0 0.8"),
    ("clone", "SHINOBI", ["Clone", "Doppelgänger", "Clon", "分身", "Clone", "Clone", "Клон", "分身"],
     "D -0.34 -0.42 0.14; L -0.34 -0.24 -0.34 0.24 1.1; L -0.34 0.24 -0.54 0.66; L -0.34 0.24 -0.14 0.66; O 0.34 -0.42 0.14 0.8; L 0.34 -0.24 0.34 0.24 0.8; L 0.34 0.24 0.14 0.66 0.8; L 0.34 0.24 0.54 0.66 0.8"),
    ("log_swap", "SHINOBI", ["Substitution", "Tausch", "Sustitución", "変わり身", "Substituição", "Substituição", "Подмена", "替身术"],
     "R -0.6 -0.18 0.44 0.18; O 0.56 0 0.2 1; C -0.2 -0.52 1 0 0.2; L -0.5 -0.52 -0.06 -0.52 0.9"),
    ("fire_jutsu", "SHINOBI", ["Fire technique", "Feuertechnik", "Técnica de fuego", "火遁", "Técnica de fogo", "Técnica de fogo", "Огненная техника", "火遁"],
     "T 0 -0.78 -0.46 0.3 0.46 0.3; D 0 0.3 0.46; T -0.4 -0.3 -0.56 0.2 -0.2 0.1; T 0.4 -0.3 0.2 0.1 0.56 0.2"),
    ("water_jutsu", "SHINOBI", ["Water technique", "Wassertechnik", "Técnica de agua", "水遁", "Técnica de água", "Técnica de água", "Водная техника", "水遁"],
     "A -0.4 0.2 0.3 180 360 1; A 0.2 0.2 0.3 180 360 1; A -0.1 0.2 0.3 0 180 1; A 0.5 0.2 0.3 0 180 1; A -0.4 -0.4 0.3 180 360 0.8; A 0.2 -0.4 0.3 180 360 0.8"),
    ("wind_jutsu", "SHINOBI", ["Wind technique", "Windtechnik", "Técnica de viento", "風遁", "Técnica de vento", "Técnica de vento", "Ветряная техника", "风遁"],
     "L -0.7 -0.3 0.3 -0.3; A 0.3 -0.5 0.2 90 300 1; L -0.7 0.1 0.5 0.1; A 0.5 0.3 0.2 -60 90 1; L -0.5 0.46 0.1 0.46"),
    ("earth_jutsu", "SHINOBI", ["Earth technique", "Erdtechnik", "Técnica de tierra", "土遁", "Técnica de terra", "Técnica de terra", "Земляная техника", "土遁"],
     "T -0.72 0.6 -0.2 -0.5 0.3 0.6; T -0.1 0.6 0.36 -0.2 0.76 0.6; L -0.8 0.66 0.8 0.66 1.2"),
    ("eye_power", "SHINOBI", ["Eye technique", "Augentechnik", "Técnica ocular", "瞳術", "Técnica ocular", "Técnica ocular", "Техника глаз", "瞳术"],
     "A 0 0.6 0.92 225 315 1; A 0 -0.6 0.92 45 135 1; O 0 0 0.24 1; D 0 0 0.09"),
    ("energy_sphere", "SHINOBI", ["Energy sphere", "Energiekugel", "Esfera de energía", "気弾", "Esfera de energia", "Esfera de energia", "Энергосфера", "能量球"],
     "O 0 0 0.6 1; A 0 0 0.36 200 380 1; A 0 0 0.36 20 200 0.6; D 0 0 0.12"),
    ("ninja_dash", "SHINOBI", ["Swift step", "Schneller Schritt", "Paso veloz", "瞬身", "Passo veloz", "Passo veloz", "Быстрый шаг", "瞬身"],
     "C 0.36 0 1 0 0.34; C 0 0 1 0 0.34; L -0.74 -0.3 -0.36 -0.3 0.8; L -0.8 0 -0.42 0 0.8; L -0.74 0.3 -0.36 0.3 0.8"),
    ("wall_run", "SHINOBI", ["Wall run", "Wandlauf", "Correr por la pared", "壁走り", "Corrida na parede", "Corrida na parede", "Бег по стене", "飞檐走壁"],
     "L 0.62 -0.8 0.62 0.8 1.3; L 0.3 0.6 0.3 -0.4 1; C 0.3 -0.4 0 -1 0.28; L -0.1 0.4 -0.1 -0.1 0.8; C -0.1 -0.1 0 -1 0.2"),
    ("summon", "SHINOBI", ["Summon", "Beschwörung", "Invocación", "口寄せ", "Invocação", "Invocação", "Призыв", "通灵术"],
     "O 0 0.2 0.56 1; L -0.56 0.2 0.56 0.2 0.7; L 0 -0.36 0 0.76 0.7; T 0 -0.84 -0.16 -0.5 0.16 -0.5"),
    ("explosive_tag", "SHINOBI", ["Explosive tag", "Sprengsiegel", "Sello explosivo", "起爆札", "Selo explosivo", "Selo explosivo", "Взрывная печать", "起爆符"],
     "L -0.3 -0.62 0.3 -0.62; L 0.3 -0.62 0.3 0.62; L 0.3 0.62 -0.3 0.62; L -0.3 0.62 -0.3 -0.62; D 0 0 0.12; L 0 -0.36 0 -0.2 0.7; L 0 0.2 0 0.36 0.7; L 0.3 -0.62 0.56 -0.84 0.8; D 0.62 -0.88 0.08"),
    ("throw", "SHINOBI", ["Throw", "Werfen", "Lanzar", "投げる", "Arremessar", "Arremessar", "Бросок", "投掷"],
     "A -0.2 0.5 0.8 240 330 1; C 0.48 0.04 0.6 0.8 0.26; D -0.62 0.4 0.12"),

    # --- More: weapons and gear ---
    ("axe", "MORE", ["Axe", "Axt", "Hacha", "斧", "Machado", "Machado", "Топор", "斧"],
     "L -0.5 0.7 0.3 -0.5 1.2; T 0.1 -0.7 0.66 -0.2 0.14 -0.24"),
    ("spear", "MORE", ["Spear", "Speer", "Lanza", "槍", "Lança", "Lança", "Копьё", "长枪"],
     "L -0.66 0.66 0.4 -0.4 1.1; T 0.72 -0.72 0.28 -0.5 0.5 -0.28"),
    ("bow", "MORE", ["Bow", "Bogen", "Arco", "弓", "Arco", "Arco", "Лук", "弓"],
     "A -0.7 0 0.9 -70 70 1.1; L -0.4 -0.84 -0.4 0.84 0.6; L -0.4 0 0.7 0 0.8; C 0.6 0 1 0 0.2"),
    ("crossbow", "MORE", ["Crossbow", "Armbrust", "Ballesta", "弩", "Besta", "Besta", "Арбалет", "弩"],
     "L 0 -0.7 0 0.7 1.1; A 0 0.6 0.8 220 320 1; L -0.62 0.06 0 0.38 0.6; L 0.62 0.06 0 0.38 0.6"),
    ("arrows", "MORE", ["Arrows", "Pfeile", "Flechas", "矢", "Flechas", "Flechas", "Стрелы", "箭矢"],
     "L -0.6 0.6 0.5 -0.5; C 0.42 -0.42 0.7 -0.7 0.2; L -0.3 0.7 0.7 -0.3; C 0.6 -0.2 0.7 -0.7 0.2; L -0.7 0.3 0.3 -0.7; C 0.22 -0.62 0.7 -0.7 0.2"),
    ("mace", "MORE", ["Mace", "Streitkolben", "Maza", "メイス", "Maça", "Maça", "Булава", "钉锤"],
     "L -0.6 0.66 0.1 -0.04 1.2; D 0.32 -0.28 0.3; T 0.4 -0.82 0.24 -0.56 0.56 -0.6; T 0.86 -0.2 0.6 -0.4 0.56 -0.08"),
    ("hammer", "MORE", ["Hammer", "Hammer", "Martillo", "槌", "Martelo", "Martelo", "Молот", "战锤"],
     "L -0.5 0.7 0.2 -0.24 1.2; R -0.1 -0.7 0.66 -0.3"),
    ("dagger", "MORE", ["Dagger", "Dolch", "Daga", "短剣", "Adaga", "Adaga", "Кинжал", "匕首"],
     "T 0.6 -0.6 0.04 0 0 -0.04; L -0.14 -0.14 0.12 0.12 1.1; L -0.04 0.04 -0.44 0.44 1.3"),
    ("javelin", "MORE", ["Javelin", "Wurfspeer", "Jabalina", "投げ槍", "Dardo", "Dardo", "Дротик", "标枪"],
     "L -0.7 0.4 0.5 -0.28 1; T 0.8 -0.46 0.42 -0.38 0.56 -0.14; L -0.4 0.6 -0.2 0.5 0.7; L -0.5 0.5 -0.3 0.4 0.7"),
    ("musket", "MORE", ["Musket", "Muskete", "Mosquete", "銃", "Mosquete", "Mosquete", "Мушкет", "火枪"],
     "L -0.74 0.36 0.74 -0.36 1.1; T -0.74 0.36 -0.5 0.66 -0.36 0.4; L -0.1 0.1 -0.06 0.3 0.8"),
    ("pistol", "MORE", ["Pistol", "Pistole", "Pistola", "拳銃", "Pistola", "Pistola", "Пистолет", "手枪"],
     "R -0.6 -0.34 0.6 -0.1; T -0.46 -0.1 -0.2 -0.1 -0.5 0.6; O -0.06 0.06 0.12 0.8"),
    ("cannon", "MORE", ["Cannon", "Kanone", "Cañón", "大砲", "Canhão", "Canhão", "Пушка", "大炮"],
     "L -0.5 0.06 0.62 -0.4 1.8; O -0.3 0.4 0.28 1; L -0.66 0.66 0.3 0.66"),
    ("bomb", "MORE", ["Bomb", "Bombe", "Bomba", "爆弾", "Bomba", "Bomba", "Бомба", "炸弹"],
     "D -0.1 0.22 0.46; L 0.22 -0.12 0.4 -0.4 0.9; D 0.52 -0.56 0.1"),
    ("helmet", "MORE", ["Helmet", "Helm", "Casco", "兜", "Elmo", "Capacete", "Шлем", "头盔"],
     "A 0 0.1 0.62 180 360 1.2; L -0.62 0.1 -0.62 0.56 1.2; L 0.62 0.1 0.62 0.56 1.2; L 0 -0.1 0 0.5 1.1; L -0.62 0.1 0.62 0.1 0.8"),
    ("armor", "MORE", ["Armor", "Rüstung", "Armadura", "鎧", "Armadura", "Armadura", "Доспех", "盔甲"],
     "L -0.6 -0.6 -0.2 -0.6; L 0.2 -0.6 0.6 -0.6; L -0.6 -0.6 -0.46 0.7; L 0.6 -0.6 0.46 0.7; L -0.46 0.7 0.46 0.7; A 0 -0.6 0.2 0 180 1; L -0.3 0 0.3 0 0.8"),
    ("boots", "MORE", ["Boots", "Stiefel", "Botas", "ブーツ", "Botas", "Botas", "Сапоги", "靴子"],
     "L -0.3 -0.7 -0.3 0.4 1.3; L -0.3 0.4 0.5 0.4 1.3; L 0.1 -0.7 0.1 0.04 1.1; A 0.1 0.4 0.36 270 360 1"),
    ("gloves", "MORE", ["Gloves", "Handschuhe", "Guantes", "手袋", "Luvas", "Luvas", "Перчатки", "手套"],
     "R -0.36 -0.1 0.3 0.6; L -0.3 -0.1 -0.3 -0.62; L -0.06 -0.1 -0.06 -0.74; L 0.18 -0.1 0.18 -0.66; L 0.3 0.2 0.6 -0.1"),
    ("ring", "MORE", ["Ring", "Ring", "Anillo", "指輪", "Anel", "Anel", "Кольцо", "戒指"],
     "O 0 0.2 0.46 1.1; T 0 -0.62 -0.22 -0.34 0.22 -0.34"),
    ("amulet", "MORE", ["Amulet", "Amulett", "Amuleto", "護符", "Amuleto", "Amuleto", "Амулет", "护符"],
     "A 0 -0.3 0.5 180 360 0.8; L -0.5 -0.3 0 0.2 0.8; L 0.5 -0.3 0 0.2 0.8; D 0 0.42 0.24"),
    ("gem", "MORE", ["Gem", "Edelstein", "Gema", "宝石", "Gema", "Gema", "Самоцвет", "宝石"],
     "L -0.6 -0.2 -0.3 -0.56; L -0.3 -0.56 0.3 -0.56; L 0.3 -0.56 0.6 -0.2; L -0.6 -0.2 0 0.66; L 0.6 -0.2 0 0.66; L -0.6 -0.2 0.6 -0.2 0.8"),
    ("coins", "MORE", ["Coins", "Münzen", "Monedas", "硬貨", "Moedas", "Moedas", "Монеты", "钱币"],
     "O -0.26 0.16 0.38 1; O 0.3 -0.22 0.34 0.9; D -0.26 0.16 0.1"),
    ("chest", "MORE", ["Chest", "Truhe", "Cofre", "宝箱", "Baú", "Baú", "Сундук", "宝箱"],
     "L -0.66 -0.1 0.66 -0.1; L -0.66 -0.1 -0.66 0.6; L 0.66 -0.1 0.66 0.6; L -0.66 0.6 0.66 0.6; A 0 -0.1 0.66 180 360 1; R -0.1 -0.04 0.1 0.24"),
    ("anvil", "MORE", ["Anvil", "Amboss", "Yunque", "金床", "Bigorna", "Bigorna", "Наковальня", "铁砧"],
     "R -0.4 -0.3 0.66 -0.04; T -0.4 -0.3 -0.86 -0.3 -0.4 -0.04; R -0.16 -0.04 0.3 0.4; R -0.44 0.4 0.56 0.6"),
    ("pickaxe", "MORE", ["Pickaxe", "Spitzhacke", "Pico", "つるはし", "Picareta", "Picareta", "Кирка", "镐"],
     "L -0.56 0.7 0.24 -0.3 1.1; A 0.2 0.3 0.84 215 325 1.2"),
    ("food", "MORE", ["Food", "Essen", "Comida", "食料", "Comida", "Comida", "Еда", "食物"],
     "D -0.18 0.16 0.4; D 0.18 0.16 0.4; L 0 -0.24 0.08 -0.6 0.9; T 0.1 -0.5 0.5 -0.66 0.36 -0.38"),
    ("meat", "MORE", ["Meat", "Fleisch", "Carne", "肉", "Carne", "Carne", "Мясо", "肉"],
     "D -0.2 -0.16 0.44; L 0.1 0.14 0.5 0.54 1.2; D 0.56 0.46 0.12; D 0.46 0.62 0.12"),
    ("drink", "MORE", ["Drink", "Trinken", "Bebida", "飲み物", "Bebida", "Bebida", "Напиток", "饮品"],
     "L -0.44 -0.6 0.44 -0.6; L -0.44 -0.6 0 0.06; L 0.44 -0.6 0 0.06; L 0 0.06 0 0.6 1.1; L -0.3 0.62 0.3 0.62 1.1"),
    ("water", "MORE", ["Water", "Wasser", "Agua", "水", "Água", "Água", "Вода", "水"],
     "T 0 -0.78 -0.4 0.14 0.4 0.14; D 0 0.24 0.42"),
    ("fire", "MORE", ["Fire", "Feuer", "Fuego", "火", "Fogo", "Fogo", "Огонь", "火"],
     "T 0 -0.8 -0.42 0.24 0.42 0.24; D 0 0.28 0.42; T 0.34 -0.34 0.14 0.08 0.54 0.08"),
    ("ice", "MORE", ["Ice", "Eis", "Hielo", "氷", "Gelo", "Gelo", "Лёд", "冰"],
     "L 0 -0.78 0 0.78; L -0.68 -0.39 0.68 0.39; L -0.68 0.39 0.68 -0.39; C 0 -0.54 0 1 0.16; C 0 0.54 0 -1 0.16"),
    ("sun", "MORE", ["Sun", "Sonne", "Sol", "太陽", "Sol", "Sol", "Солнце", "太阳"],
     "D 0 0 0.3; L 0 -0.5 0 -0.8; L 0 0.5 0 0.8; L -0.5 0 -0.8 0; L 0.5 0 0.8 0; L -0.36 -0.36 -0.56 -0.56; L 0.36 0.36 0.56 0.56; L 0.36 -0.36 0.56 -0.56; L -0.36 0.36 -0.56 0.56"),
    ("moon", "MORE", ["Moon", "Mond", "Luna", "月", "Lua", "Lua", "Луна", "月亮"],
     "A 0 0 0.6 60 300 1.4; A 0.36 0 0.5 105 255 1"),
    ("cloud", "MORE", ["Cloud", "Wolke", "Nube", "雲", "Nuvem", "Nuvem", "Облако", "云"],
     "D -0.36 0.16 0.3; D 0.06 -0.06 0.38; D 0.42 0.18 0.26; R -0.36 0.14 0.42 0.44"),
    ("rain", "MORE", ["Rain", "Regen", "Lluvia", "雨", "Chuva", "Chuva", "Дождь", "雨"],
     "D -0.3 -0.3 0.24; D 0.1 -0.42 0.3; D 0.4 -0.26 0.2; R -0.3 -0.32 0.4 -0.06; L -0.4 0.2 -0.5 0.5; L 0 0.2 -0.1 0.5; L 0.4 0.2 0.3 0.5"),
    ("tree", "MORE", ["Tree", "Baum", "Árbol", "木", "Árvore", "Árvore", "Дерево", "树"],
     "T 0 -0.8 -0.5 0.1 0.5 0.1; T 0 -0.4 -0.6 0.46 0.6 0.46; R -0.1 0.46 0.1 0.8"),
    ("mountain", "MORE", ["Mountain", "Berg", "Montaña", "山", "Montanha", "Montanha", "Гора", "山"],
     "T -0.2 -0.6 -0.8 0.6 0.4 0.6; T 0.36 -0.2 0 0.6 0.8 0.6"),
    ("waves", "MORE", ["Waves", "Wellen", "Olas", "波", "Ondas", "Ondas", "Волны", "波浪"],
     "A -0.45 -0.2 0.25 180 360; A 0.05 -0.2 0.25 0 180; A 0.55 -0.2 0.25 180 360; A -0.45 0.3 0.25 180 360; A 0.05 0.3 0.25 0 180; A 0.55 0.3 0.25 180 360"),
    ("skull", "MORE", ["Skull", "Schädel", "Calavera", "髑髏", "Caveira", "Caveira", "Череп", "骷髅"],
     "O 0 -0.14 0.5 1.1; D -0.2 -0.14 0.12; D 0.2 -0.14 0.12; R -0.24 0.34 0.24 0.6; L -0.08 0.36 -0.08 0.6 0.5; L 0.08 0.36 0.08 0.6 0.5"),
    ("crossbones", "MORE", ["Crossbones", "Knochen", "Huesos", "骨", "Ossos", "Ossos", "Кости", "交叉骨"],
     "L -0.6 -0.6 0.6 0.6 1.1; L 0.6 -0.6 -0.6 0.6 1.1; D -0.66 -0.56 0.12; D -0.56 -0.66 0.12; D 0.66 0.56 0.12; D 0.56 0.66 0.12; D 0.66 -0.56 0.12; D 0.56 -0.66 0.12; D -0.66 0.56 0.12; D -0.56 0.66 0.12"),
    ("claw", "MORE", ["Claw", "Klaue", "Garra", "爪", "Garra", "Garra", "Коготь", "利爪"],
     "A -0.9 -0.6 1.1 0 70 1; A -0.6 -0.8 1.1 10 75 1; A -0.3 -1 1.1 20 80 1"),
    ("paw", "MORE", ["Paw", "Pfote", "Pata", "肉球", "Pata", "Pata", "Лапа", "爪印"],
     "D 0 0.3 0.3; D -0.46 -0.1 0.14; D -0.18 -0.44 0.14; D 0.18 -0.44 0.14; D 0.46 -0.1 0.14"),
    ("feather", "MORE", ["Feather", "Feder", "Pluma", "羽根", "Pena", "Pena", "Перо", "羽毛"],
     "L -0.6 0.7 0.5 -0.5 0.8; A 0.6 0.6 1 200 250 1.1; A -0.6 -0.6 1 20 70 1.1"),
    ("horseshoe", "MORE", ["Horseshoe", "Hufeisen", "Herradura", "蹄鉄", "Ferradura", "Ferradura", "Подкова", "马蹄铁"],
     "A 0 0 0.52 150 390 1.4; D -0.45 0.26 0.08; D 0.45 0.26 0.08"),
    ("wheel", "MORE", ["Wheel", "Rad", "Rueda", "車輪", "Roda", "Roda", "Колесо", "车轮"],
     "O 0 0 0.66 1.1; D 0 0 0.14; L 0 -0.66 0 0.66 0.7; L -0.66 0 0.66 0 0.7; L -0.47 -0.47 0.47 0.47 0.7; L 0.47 -0.47 -0.47 0.47 0.7"),
    ("ship", "MORE", ["Ship", "Schiff", "Barco", "船", "Navio", "Navio", "Корабль", "船"],
     "T -0.7 0.3 0.7 0.3 0.4 0.66; R -0.4 0.3 0.4 0.66; L 0 0.3 0 -0.8; T 0 -0.7 0 0.14 0.56 0.14"),
    ("castle", "MORE", ["Castle", "Burg", "Castillo", "城", "Castelo", "Castelo", "Замок", "城堡"],
     "R -0.7 -0.3 0.7 0.7; R -0.7 -0.6 -0.44 -0.3; R -0.13 -0.6 0.13 -0.3; R 0.44 -0.6 0.7 -0.3"),
    ("house", "MORE", ["House", "Haus", "Casa", "家", "Casa", "Casa", "Дом", "房屋"],
     "T 0 -0.74 -0.72 -0.06 0.72 -0.06; L -0.5 -0.06 -0.5 0.66; L 0.5 -0.06 0.5 0.66; L -0.5 0.66 0.5 0.66; R -0.14 0.26 0.14 0.66"),
    ("village", "MORE", ["Village", "Dorf", "Aldea", "村", "Aldeia", "Vila", "Деревня", "村庄"],
     "T -0.36 -0.4 -0.8 0.06 0.08 0.06; R -0.66 0.06 -0.06 0.6; T 0.36 -0.2 0 0.2 0.72 0.2; R 0.08 0.2 0.64 0.6"),
    ("bridge", "MORE", ["Bridge", "Brücke", "Puente", "橋", "Ponte", "Ponte", "Мост", "桥"],
     "L -0.8 -0.1 0.8 -0.1 1.2; A 0 0.6 0.56 180 360 1; L -0.8 -0.1 -0.8 0.6; L 0.8 -0.1 0.8 0.6"),
    ("gate", "MORE", ["Gate", "Tor", "Puerta", "門", "Portão", "Portão", "Ворота", "城门"],
     "A 0 0 0.6 180 360 1.2; L -0.6 0 -0.6 0.7 1.2; L 0.6 0 0.6 0.7 1.2; L -0.3 -0.5 -0.3 0.7 0.7; L 0 -0.6 0 0.7 0.7; L 0.3 -0.5 0.3 0.7 0.7"),
    ("ladder", "MORE", ["Ladder", "Leiter", "Escalera", "梯子", "Escada", "Escada", "Лестница", "梯子"],
     "L -0.36 -0.8 -0.36 0.8 1.1; L 0.36 -0.8 0.36 0.8 1.1; L -0.36 -0.5 0.36 -0.5; L -0.36 -0.16 0.36 -0.16; L -0.36 0.18 0.36 0.18; L -0.36 0.52 0.36 0.52"),
    ("trap", "MORE", ["Trap", "Falle", "Trampa", "罠", "Armadilha", "Armadilha", "Ловушка", "陷阱"],
     "L -0.8 0.5 0.8 0.5 1.2; T -0.6 0.5 -0.48 -0.2 -0.36 0.5; T -0.2 0.5 -0.08 -0.3 0.04 0.5; T 0.2 0.5 0.32 -0.2 0.44 0.5"),
    ("campfire", "MORE", ["Campfire", "Lagerfeuer", "Hoguera", "焚き火", "Fogueira", "Fogueira", "Костёр", "篝火"],
     "T 0 -0.7 -0.32 0.16 0.32 0.16; D 0 0.16 0.3; L -0.6 0.66 0.6 0.4 1.1; L -0.6 0.4 0.6 0.66 1.1"),
    ("lantern", "MORE", ["Lantern", "Laterne", "Linterna", "提灯", "Lanterna", "Lanterna", "Фонарь", "灯笼"],
     "O 0 -0.66 0.12 0.8; L -0.36 -0.44 0.36 -0.44; L -0.36 0.6 0.36 0.6; L -0.3 -0.44 -0.3 0.6; L 0.3 -0.44 0.3 0.6; D 0 0.1 0.16"),
    ("clock", "MORE", ["Clock", "Uhr", "Reloj", "時計", "Relógio", "Relógio", "Часы", "时钟"],
     "O 0 0 0.66 1.1; L 0 0 0 -0.44; L 0 0 0.32 0.16"),
    ("map_scroll", "MORE", ["Map", "Karte", "Mapa", "地図", "Mapa", "Mapa", "Карта", "地图"],
     "L -0.7 -0.5 -0.24 -0.7; L -0.24 -0.7 0.24 -0.5; L 0.24 -0.5 0.7 -0.7; L -0.7 -0.5 -0.7 0.7; L 0.7 -0.7 0.7 0.5; L -0.7 0.7 -0.24 0.5; L -0.24 0.5 0.24 0.7; L 0.24 0.7 0.7 0.5; L -0.24 -0.7 -0.24 0.5 0.6; L 0.24 -0.5 0.24 0.7 0.6"),
    ("compass", "MORE", ["Compass", "Kompass", "Brújula", "方位磁針", "Bússola", "Bússola", "Компас", "指南针"],
     "O 0 0 0.68 1; T 0 -0.5 -0.14 0 0.14 0; T 0 0.5 -0.14 0 0.14 0"),
    ("spyglass", "MORE", ["Spyglass", "Fernrohr", "Catalejo", "望遠鏡", "Luneta", "Luneta", "Подзорная труба", "望远镜"],
     "L -0.66 0.4 0.66 -0.4 1.6; L -0.3 0.18 0.1 -0.06 2.2; O 0.7 -0.42 0.08 0.8"),
    ("banner", "MORE", ["Banner", "Banner", "Estandarte", "旗", "Estandarte", "Estandarte", "Знамя", "旗帜"],
     "L -0.5 -0.8 -0.5 0.8 1.1; R -0.5 -0.7 0.5 0.1; T 0.5 -0.7 0.5 0.1 0.2 -0.3"),
    ("drum", "MORE", ["Drum", "Trommel", "Tambor", "太鼓", "Tambor", "Tambor", "Барабан", "鼓"],
     "L -0.56 -0.2 -0.56 0.56; L 0.56 -0.2 0.56 0.56; L -0.56 -0.2 0.56 -0.2; L -0.56 0.56 0.56 0.56; L -0.56 -0.2 -0.2 0.56 0.7; L -0.2 0.56 0.2 -0.2 0.7; L 0.2 -0.2 0.56 0.56 0.7; L -0.1 -0.3 -0.6 -0.8 0.9; L 0.1 -0.3 0.6 -0.8 0.9; D -0.62 -0.82 0.1; D 0.62 -0.82 0.1"),
    ("trumpet", "MORE", ["Trumpet", "Trompete", "Trompeta", "ラッパ", "Trombeta", "Trombeta", "Труба", "号角"],
     "L -0.7 0 0.2 0 1; T 0.2 0 0.7 -0.4 0.7 0.4; O -0.2 0.14 0.14 0.7"),
    ("music", "MORE", ["Music", "Musik", "Música", "音楽", "Música", "Música", "Музыка", "音乐"],
     "L -0.2 0.5 -0.2 -0.6 1; L 0.4 0.3 0.4 -0.76 1; L -0.2 -0.6 0.4 -0.76 1.4; D -0.36 0.5 0.18; D 0.24 0.3 0.18"),
    ("question", "MORE", ["Question", "Frage", "Pregunta", "質問", "Pergunta", "Pergunta", "Вопрос", "问号"],
     "A 0 -0.3 0.36 180 450 1.2; L 0 0.06 0 0.3 1.2; D 0 0.6 0.12"),
    ("alert", "MORE", ["Alert", "Achtung", "Alerta", "警告", "Alerta", "Alerta", "Тревога", "警报"],
     "L 0 -0.74 -0.74 0.6; L 0 -0.74 0.74 0.6; L -0.74 0.6 0.74 0.6; L 0 -0.3 0 0.2 1.2; D 0 0.4 0.08"),
    ("info", "MORE", ["Info", "Info", "Info", "情報", "Info", "Info", "Инфо", "信息"],
     "O 0 0 0.7 1; D 0 -0.34 0.1; L 0 -0.1 0 0.44 1.2"),
    ("plus", "MORE", ["Plus", "Plus", "Más", "プラス", "Mais", "Mais", "Плюс", "加"],
     "L 0 -0.6 0 0.6 1.3; L -0.6 0 0.6 0 1.3"),
    ("minus", "MORE", ["Minus", "Minus", "Menos", "マイナス", "Menos", "Menos", "Минус", "减"],
     "L -0.6 0 0.6 0 1.3"),
    ("confirm", "MORE", ["Confirm", "Bestätigen", "Confirmar", "決定", "Confirmar", "Confirmar", "Подтвердить", "确认"],
     "O 0 0 0.7 1; L -0.34 0 -0.08 0.28 1.2; L -0.08 0.28 0.38 -0.26 1.2"),
    ("deny", "MORE", ["Deny", "Ablehnen", "Rechazar", "拒否", "Recusar", "Recusar", "Отказ", "拒绝"],
     "O 0 0 0.7 1; L -0.5 0.5 0.5 -0.5 1.1"),
    ("lock", "MORE", ["Lock", "Schloss", "Candado", "鍵", "Cadeado", "Cadeado", "Замок", "锁"],
     "R -0.5 -0.06 0.5 0.66; A 0 -0.1 0.32 180 360 1.1; L -0.32 -0.1 -0.32 -0.06 1.1; L 0.32 -0.1 0.32 -0.06 1.1"),
    ("unlock", "MORE", ["Unlock", "Öffnen", "Abrir", "解錠", "Destrancar", "Destrancar", "Открыть", "解锁"],
     "R -0.5 -0.06 0.5 0.66; A 0.36 -0.3 0.32 180 360 1.1; L 0.04 -0.3 0.04 -0.06 1.1"),
    ("settings", "MORE", ["Settings", "Einstellungen", "Ajustes", "設定", "Definições", "Configurações", "Настройки", "设置"],
     "O 0 0 0.38 1.4; D 0 0 0.12; L 0 -0.76 0 -0.46 1.6; L 0 0.46 0 0.76 1.6; L -0.76 0 -0.46 0 1.6; L 0.46 0 0.76 0 1.6; L -0.54 -0.54 -0.33 -0.33 1.6; L 0.33 0.33 0.54 0.54 1.6; L 0.54 -0.54 0.33 -0.33 1.6; L -0.33 0.33 -0.54 0.54 1.6"),
    ("search", "MORE", ["Search", "Suchen", "Buscar", "検索", "Procurar", "Buscar", "Поиск", "搜索"],
     "O -0.16 -0.16 0.42 1.1; L 0.16 0.16 0.66 0.66 1.4"),
    ("save", "MORE", ["Save", "Speichern", "Guardar", "保存", "Guardar", "Salvar", "Сохранить", "保存"],
     "L -0.62 -0.66 0.4 -0.66; L 0.4 -0.66 0.62 -0.44; L 0.62 -0.44 0.62 0.66; L 0.62 0.66 -0.62 0.66; L -0.62 0.66 -0.62 -0.66; R -0.34 -0.66 0.26 -0.3; R -0.36 0.16 0.36 0.66"),
    ("load", "MORE", ["Load", "Laden", "Cargar", "ロード", "Carregar", "Carregar", "Загрузить", "读取"],
     "L -0.7 -0.5 -0.2 -0.5; L -0.2 -0.5 -0.06 -0.32; L -0.06 -0.32 0.7 -0.32; L -0.7 -0.5 -0.7 0.6; L 0.7 -0.32 0.7 0.6; L -0.7 0.6 0.7 0.6"),
    ("screenshot", "MORE", ["Screenshot", "Bildschirmfoto", "Captura", "スクリーンショット", "Captura de ecrã", "Captura de tela", "Снимок экрана", "截图"],
     "L -0.7 -0.4 0.7 -0.4; L 0.7 -0.4 0.7 0.6; L 0.7 0.6 -0.7 0.6; L -0.7 0.6 -0.7 -0.4; R -0.3 -0.62 0.3 -0.4; O 0 0.1 0.26 1"),
    ("cycle", "MORE", ["Cycle", "Wechseln", "Ciclar", "切替", "Alternar", "Alternar", "Переключить", "循环"],
     "A 0 0 0.56 200 340 1; C 0.5 -0.22 0.4 0.9 0.2; A 0 0 0.56 20 160 1; C -0.5 0.22 -0.4 -0.9 0.2"),
    ("undo", "MORE", ["Undo", "Rückgängig", "Deshacer", "元に戻す", "Desfazer", "Desfazer", "Отменить", "撤销"],
     "A 0.1 0.1 0.5 180 450 1; C -0.4 0.06 0 -1 0.24"),
    ("redo", "MORE", ["Redo", "Wiederholen", "Rehacer", "やり直す", "Refazer", "Refazer", "Повторить", "重做"],
     "A -0.1 0.1 0.5 90 360 1; C 0.4 0.06 0 -1 0.24"),
    ("menu", "MORE", ["Menu", "Menü", "Menú", "メニュー", "Menu", "Menu", "Меню", "菜单"],
     "L -0.6 -0.46 0.6 -0.46 1.2; L -0.6 0 0.6 0 1.2; L -0.6 0.46 0.6 0.46 1.2"),
    ("grid", "MORE", ["Grid", "Raster", "Cuadrícula", "グリッド", "Grelha", "Grade", "Сетка", "网格"],
     "R -0.66 -0.66 -0.1 -0.1; R 0.1 -0.66 0.66 -0.1; R -0.66 0.1 -0.1 0.66; R 0.1 0.1 0.66 0.66"),
    ("list", "MORE", ["List", "Liste", "Lista", "リスト", "Lista", "Lista", "Список", "列表"],
     "D -0.56 -0.46 0.1; D -0.56 0 0.1; D -0.56 0.46 0.1; L -0.3 -0.46 0.66 -0.46; L -0.3 0 0.66 0; L -0.3 0.46 0.66 0.46"),
    ("person", "MORE", ["Person", "Person", "Persona", "人", "Pessoa", "Pessoa", "Человек", "人物"],
     "O 0 -0.42 0.24 1.1; A 0 0.66 0.56 180 360 1.2"),
    ("group", "MORE", ["Group", "Gruppe", "Grupo", "集団", "Grupo", "Grupo", "Группа", "群组"],
     "O 0 -0.4 0.2 1; A 0 0.5 0.44 180 360 1; O -0.5 -0.2 0.16 0.8; O 0.5 -0.2 0.16 0.8; A -0.5 0.6 0.34 190 300 0.8; A 0.5 0.6 0.34 240 350 0.8"),
    ("noble", "MORE", ["Noble", "Adliger", "Noble", "貴族", "Nobre", "Nobre", "Знать", "贵族"],
     "O 0 -0.18 0.22 1; A 0 0.76 0.5 180 360 1.1; T -0.3 -0.48 -0.3 -0.8 -0.1 -0.56; T 0 -0.48 0 -0.86 0.14 -0.56; T 0.3 -0.48 0.3 -0.8 0.1 -0.56"),
    ("soldier", "MORE", ["Soldier", "Soldat", "Soldado", "兵士", "Soldado", "Soldado", "Солдат", "士兵"],
     "O -0.16 -0.42 0.2 1; A -0.16 0.66 0.46 180 360 1.1; L 0.5 -0.8 0.5 0.7 1; T 0.5 -0.86 0.38 -0.6 0.62 -0.6"),
    ("archer", "MORE", ["Archer", "Bogenschütze", "Arquero", "弓兵", "Arqueiro", "Arqueiro", "Лучник", "弓手"],
     "O -0.3 -0.42 0.2 1; A -0.3 0.66 0.46 180 360 1.1; A 0.04 0 0.7 -60 60 1; L 0.39 -0.6 0.39 0.6 0.6"),
    ("cavalry", "MORE", ["Cavalry", "Kavallerie", "Caballería", "騎兵", "Cavalaria", "Cavalaria", "Кавалерия", "骑兵"],
     "L -0.6 0 0.4 0 1.3; L 0.4 0 0.66 -0.4 1.1; L -0.5 0 -0.6 0.6; L -0.3 0 -0.2 0.6; L 0.2 0 0.1 0.6; L 0.36 0 0.46 0.6; O -0.1 -0.5 0.16 0.9"),
    ("stop_hand", "MORE", ["Stop", "Stopp", "Alto", "止まれ", "Parar", "Parar", "Стоп", "停止"],
     "R -0.4 -0.1 0.36 0.6; L -0.3 -0.1 -0.3 -0.6; L -0.1 -0.1 -0.1 -0.74; L 0.1 -0.1 0.1 -0.7; L 0.3 -0.1 0.3 -0.56; L -0.4 0.2 -0.66 -0.06"),
    ("round_shield", "MORE", ["Round shield", "Rundschild", "Escudo redondo", "丸盾", "Escudo redondo", "Escudo redondo", "Круглый щит", "圆盾"],
     "O 0 0 0.66 1.2; D 0 0 0.16; O 0 0 0.4 0.6"),
    ("broken_heart", "MORE", ["Wound", "Wunde", "Herida", "負傷", "Ferida", "Ferida", "Рана", "伤势"],
     "D -0.26 -0.2 0.3; D 0.26 -0.2 0.3; T -0.56 -0.1 0.56 -0.1 0 0.7; L 0 -0.4 -0.12 0 1.2; L -0.12 0 0.12 0.24 1.2; L 0.12 0.24 0 0.7 1.2"),
    ("rally", "MORE", ["Rally", "Sammeln", "Reagrupar", "集結", "Reagrupar", "Reagrupar", "Сбор", "集结"],
     "C -0.4 0 1 0 0.24; C 0.4 0 -1 0 0.24; C 0 -0.4 0 1 0.24; C 0 0.4 0 -1 0.24; D 0 0 0.1"),
    ("spread", "MORE", ["Spread out", "Ausschwärmen", "Dispersarse", "散開", "Dispersar", "Dispersar", "Рассредоточиться", "散开"],
     "C -0.56 0 -1 0 0.24; C 0.56 0 1 0 0.24; C 0 -0.56 0 -1 0.24; C 0 0.56 0 1 0.24; D 0 0 0.1"),
    ("charge", "MORE", ["Charge", "Angriff", "Carga", "突撃", "Carga", "Carga", "Атака", "冲锋"],
     "C 0 -0.1 0 -1 0.4; C 0 0.34 0 -1 0.4; L 0 0.7 0 0.2 1"),
    ("retreat", "MORE", ["Retreat", "Rückzug", "Retirada", "撤退", "Retirada", "Retirada", "Отступление", "撤退"],
     "C 0 0.1 0 1 0.4; C 0 -0.34 0 1 0.4; L 0 -0.7 0 -0.2 1"),
    ("hold", "MORE", ["Hold", "Halten", "Mantener", "待機", "Manter", "Segurar", "Стоять", "坚守"],
     "L -0.56 -0.56 0.56 -0.56 1.1; L 0.56 -0.56 0.56 0.56 1.1; L 0.56 0.56 -0.56 0.56 1.1; L -0.56 0.56 -0.56 -0.56 1.1; D 0 0 0.16"),
    ("target", "MORE", ["Target", "Ziel", "Objetivo", "標的", "Alvo", "Alvo", "Цель", "目标"],
     "O 0 0 0.7 1; O 0 0 0.42 1; D 0 0 0.14"),
    ("hunt", "MORE", ["Hunt", "Jagd", "Caza", "狩り", "Caça", "Caça", "Охота", "狩猎"],
     "T -0.5 -0.66 -0.2 -0.2 -0.56 -0.14; T 0.5 -0.66 0.2 -0.2 0.56 -0.14; O 0 0.1 0.5 1; D -0.18 0.02 0.08; D 0.18 0.02 0.08; T 0 0.36 -0.1 0.24 0.1 0.24"),
    ("trade", "MORE", ["Trade", "Handel", "Comercio", "交易", "Comércio", "Comércio", "Торговля", "交易"],
     "L -0.6 -0.3 0.5 -0.3 1; C 0.4 -0.3 1 0 0.22; L 0.6 0.3 -0.5 0.3 1; C -0.4 0.3 -1 0 0.22"),
    ("recruit", "MORE", ["Recruit", "Rekrutieren", "Reclutar", "募兵", "Recrutar", "Recrutar", "Нанять", "招募"],
     "O -0.2 -0.4 0.22 1; A -0.2 0.6 0.5 180 360 1.1; L 0.5 -0.3 0.5 0.2 1.1; L 0.26 -0.05 0.74 -0.05 1.1"),
    ("prisoner", "MORE", ["Prisoner", "Gefangener", "Prisionero", "捕虜", "Prisioneiro", "Prisioneiro", "Пленник", "俘虏"],
     "L -0.62 -0.7 0.62 -0.7 1.2; L -0.62 0.7 0.62 0.7 1.2; L -0.44 -0.7 -0.44 0.7; L -0.15 -0.7 -0.15 0.7; L 0.15 -0.7 0.15 0.7; L 0.44 -0.7 0.44 0.7"),
    ("quest", "MORE", ["Quest", "Auftrag", "Misión", "依頼", "Missão", "Missão", "Задание", "任务"],
     "L -0.5 -0.7 0.5 -0.7; L 0.5 -0.7 0.5 0.7; L 0.5 0.7 -0.5 0.7; L -0.5 0.7 -0.5 -0.7; L -0.26 -0.36 0.26 -0.36 0.7; L -0.26 -0.06 0.26 -0.06 0.7; L -0.26 0.24 0.06 0.24 0.7; T 0.04 0.7 0.24 0.7 0.24 0.42"),
    ("journal", "MORE", ["Journal", "Tagebuch", "Diario", "日誌", "Diário", "Diário", "Журнал", "日志"],
     "L -0.56 -0.7 0.5 -0.7; L 0.5 -0.7 0.5 0.7; L 0.5 0.7 -0.56 0.7; L -0.56 0.7 -0.56 -0.7; L -0.36 -0.7 -0.36 0.7 0.7; L -0.16 -0.36 0.3 -0.36 0.7; L -0.16 -0.06 0.3 -0.06 0.7"),
    ("skills", "MORE", ["Skills", "Fertigkeiten", "Habilidades", "スキル", "Perícias", "Habilidades", "Навыки", "技能"],
     "R -0.6 0.2 -0.3 0.7; R -0.15 -0.1 0.15 0.7; R 0.3 -0.5 0.6 0.7"),
    ("inventory", "MORE", ["Inventory", "Inventar", "Inventario", "所持品", "Inventário", "Inventário", "Инвентарь", "物品栏"],
     "L -0.6 -0.3 0.6 -0.3; L -0.6 -0.3 -0.6 0.66; L 0.6 -0.3 0.6 0.66; L -0.6 0.66 0.6 0.66; A 0 -0.3 0.3 180 360 1; L -0.6 0.16 0.6 0.16 0.7"),
    ("character", "MORE", ["Character", "Charakter", "Personaje", "キャラクター", "Personagem", "Personagem", "Персонаж", "角色"],
     "O 0 -0.3 0.3 1.1; A 0 0.78 0.56 180 360 1.2; O 0 0 0.84 0.6"),
    ("party", "MORE", ["Party", "Trupp", "Grupo", "部隊", "Grupo", "Grupo", "Отряд", "队伍"],
     "L -0.5 -0.8 -0.5 0.8 1; T -0.5 -0.8 0.4 -0.56 -0.5 -0.3; O 0.3 0.24 0.16 0.9; A 0.3 0.8 0.34 180 360 0.9"),
    ("faction", "MORE", ["Faction", "Fraktion", "Facción", "勢力", "Facção", "Facção", "Фракция", "阵营"],
     "L -0.56 -0.6 0.56 -0.6; L -0.56 -0.6 -0.56 0.1; L 0.56 -0.6 0.56 0.1; L -0.56 0.1 0 0.74; L 0.56 0.1 0 0.74; T 0 -0.36 -0.2 0.1 0.2 0.1"),
    ("diplomacy", "MORE", ["Diplomacy", "Diplomatie", "Diplomacia", "外交", "Diplomacia", "Diplomacia", "Дипломатия", "外交"],
     "L -0.8 0 -0.3 0 1.2; L 0.8 0 0.3 0 1.2; R -0.34 -0.16 0.34 0.16; L -0.2 -0.16 -0.2 -0.36 0.8; L 0 -0.16 0 -0.4 0.8; L 0.2 -0.16 0.2 -0.36 0.8"),
    ("siege", "MORE", ["Siege", "Belagerung", "Asedio", "攻城", "Cerco", "Cerco", "Осада", "攻城"],
     "R -0.2 -0.2 0.7 0.7; R 0.5 -0.46 0.7 -0.2; R 0.1 -0.46 0.3 -0.2; L -0.8 0.7 -0.3 -0.3 1.1; L -0.6 0.7 -0.1 -0.3 1.1; L -0.66 0.4 -0.46 0.4 0.8; L -0.52 0.1 -0.32 0.1 0.8"),
    ("tournament", "MORE", ["Tournament", "Turnier", "Torneo", "大会", "Torneio", "Torneio", "Турнир", "比武"],
     "A 0 -0.3 0.44 0 180 1.2; L -0.44 -0.3 0.44 -0.3 1.2; L 0 0.14 0 0.5 1.1; L -0.32 0.6 0.32 0.6 1.4; A -0.5 -0.14 0.16 90 270 0.8; A 0.5 -0.14 0.16 -90 90 0.8"),
    ("arena", "MORE", ["Arena", "Arena", "Arena", "闘技場", "Arena", "Arena", "Арена", "竞技场"],
     "A 0 0.2 0.66 180 360 1; L -0.66 0.2 0.66 0.2; L -0.66 0.2 -0.66 0.6; L 0.66 0.2 0.66 0.6; L -0.66 0.6 0.66 0.6; L -0.33 0.2 -0.33 0.6 0.7; L 0 0.2 0 0.6 0.7; L 0.33 0.2 0.33 0.6 0.7; L -0.52 -0.16 0.52 -0.16 0.7"),
    ("tavern", "MORE", ["Tavern", "Taverne", "Taberna", "酒場", "Taberna", "Taverna", "Таверна", "酒馆"],
     "R -0.5 -0.4 0.3 0.66; A 0.3 0.1 0.3 270 450 1.1; L -0.5 -0.56 0.3 -0.56 1.2"),
    ("church", "MORE", ["Temple", "Tempel", "Templo", "寺院", "Templo", "Templo", "Храм", "寺庙"],
     "T 0 -0.4 -0.6 0.06 0.6 0.06; R -0.44 0.06 0.44 0.7; L 0 -0.86 0 -0.4; L -0.16 -0.7 0.16 -0.7"),
    ("mine", "MORE", ["Mine", "Mine", "Mina", "鉱山", "Mina", "Mina", "Шахта", "矿场"],
     "A 0 0.66 0.66 180 360 1.2; L -0.8 0.66 0.8 0.66 1.1; L -0.4 0.66 0.2 -0.06 0.9; L 0.4 0.66 -0.2 -0.06 0.9"),
    ("farm", "MORE", ["Farm", "Bauernhof", "Granja", "農場", "Quinta", "Fazenda", "Ферма", "农场"],
     "L 0 -0.8 0 0.8 1; L 0 -0.4 -0.36 -0.66 0.9; L 0 -0.4 0.36 -0.66 0.9; L 0 0 -0.36 -0.26 0.9; L 0 0 0.36 -0.26 0.9; L 0 0.4 -0.36 0.14 0.9; L 0 0.4 0.36 0.14 0.9"),
    ("weather", "MORE", ["Weather", "Wetter", "Clima", "天気", "Tempo", "Clima", "Погода", "天气"],
     "O -0.24 -0.2 0.26 1; L -0.24 -0.7 -0.24 -0.6; L -0.74 -0.2 -0.64 -0.2; L -0.6 -0.56 -0.52 -0.48; L 0.12 -0.56 0.2 -0.64; D 0.04 0.3 0.22; D 0.38 0.2 0.28; R 0.04 0.28 0.62 0.52"),
    ("night", "MORE", ["Night", "Nacht", "Noche", "夜", "Noite", "Noite", "Ночь", "夜晚"],
     "A 0 0 0.6 60 300 1.4; A 0.36 0 0.5 105 255 1; D 0.56 -0.5 0.07; D 0.7 0.36 0.06"),
    ("speed_up", "MORE", ["Speed up", "Schneller", "Acelerar", "加速", "Acelerar", "Acelerar", "Ускорить", "加速"],
     "T -0.66 -0.5 -0.66 0.5 0 0; T 0 -0.5 0 0.5 0.66 0"),
    ("slow_down", "MORE", ["Slow down", "Langsamer", "Desacelerar", "減速", "Abrandar", "Desacelerar", "Замедлить", "减速"],
     "T 0.66 -0.5 0.66 0.5 0 0; T 0 -0.5 0 0.5 -0.66 0"),
    ("record", "MORE", ["Record", "Aufnehmen", "Grabar", "録画", "Gravar", "Gravar", "Запись", "录制"],
     "O 0 0 0.66 1; D 0 0 0.36"),
    ("volume", "MORE", ["Volume", "Lautstärke", "Volumen", "音量", "Volume", "Volume", "Громкость", "音量"],
     "R -0.7 -0.2 -0.4 0.2; T -0.4 -0.2 0 -0.56 0 0.2; T -0.4 0.2 0 -0.2 0 0.56; A 0.1 0 0.3 -50 50 1; A 0.1 0 0.56 -50 50 1"),
    ("mute", "MORE", ["Mute", "Stumm", "Silenciar", "消音", "Silenciar", "Silenciar", "Без звука", "静音"],
     "R -0.7 -0.2 -0.4 0.2; T -0.4 -0.2 0 -0.56 0 0.2; T -0.4 0.2 0 -0.2 0 0.56; L 0.2 -0.26 0.66 0.26; L 0.66 -0.26 0.2 0.26"),
    ("fullscreen", "MORE", ["Full screen", "Vollbild", "Pantalla completa", "全画面", "Ecrã inteiro", "Tela cheia", "Полный экран", "全屏"],
     "L -0.7 -0.7 -0.3 -0.7; L -0.7 -0.7 -0.7 -0.3; L 0.7 -0.7 0.3 -0.7; L 0.7 -0.7 0.7 -0.3; L -0.7 0.7 -0.3 0.7; L -0.7 0.7 -0.7 0.3; L 0.7 0.7 0.3 0.7; L 0.7 0.7 0.7 0.3"),
    ("hide_hud", "MORE", ["Hide HUD", "HUD aus", "Ocultar HUD", "HUD非表示", "Ocultar HUD", "Ocultar HUD", "Скрыть HUD", "隐藏界面"],
     "A 0 0.6 0.92 225 315 1; A 0 -0.6 0.92 45 135 1; O 0 0 0.2 1; L -0.66 0.66 0.66 -0.66 1"),
    ("one", "MORE", ["Slot 1", "Platz 1", "Ranura 1", "枠1", "Espaço 1", "Espaço 1", "Слот 1", "栏位1"],
     "O 0 0 0.72 0.8; L 0.04 -0.44 0.04 0.44 1.2; L 0.04 -0.44 -0.2 -0.22 1"),
    ("two", "MORE", ["Slot 2", "Platz 2", "Ranura 2", "枠2", "Espaço 2", "Espaço 2", "Слот 2", "栏位2"],
     "O 0 0 0.72 0.8; A 0 -0.16 0.26 200 380 1.1; L 0.24 -0.1 -0.26 0.42 1.1; L -0.26 0.42 0.28 0.42 1.1"),
    ("three", "MORE", ["Slot 3", "Platz 3", "Ranura 3", "枠3", "Espaço 3", "Espaço 3", "Слот 3", "栏位3"],
     "O 0 0 0.72 0.8; A 0 -0.2 0.22 200 450 1.1; A 0 0.22 0.22 270 520 1.1"),
    ("four", "MORE", ["Slot 4", "Platz 4", "Ranura 4", "枠4", "Espaço 4", "Espaço 4", "Слот 4", "栏位4"],
     "O 0 0 0.72 0.8; L 0.12 -0.44 0.12 0.44 1.1; L 0.12 -0.44 -0.28 0.16 1.1; L -0.28 0.16 0.3 0.16 1.1"),
    ("five", "MORE", ["Slot 5", "Platz 5", "Ranura 5", "枠5", "Espaço 5", "Espaço 5", "Слот 5", "栏位5"],
     "O 0 0 0.72 0.8; L 0.24 -0.42 -0.18 -0.42 1.1; L -0.18 -0.42 -0.2 -0.04 1.1; A 0 0.18 0.24 220 480 1.1"),
]


def parse_steps(key: str, text: str) -> list[tuple[str, list[float]]]:
    arity = {"L": (4, 5), "T": (6, 6), "R": (4, 4), "D": (3, 3), "O": (3, 4), "A": (5, 6), "C": (5, 5)}
    steps = []
    for part in text.split(";"):
        bits = part.split()
        if not bits:
            continue
        op, nums = bits[0], [float(x) for x in bits[1:]]
        lo, hi = arity[op]
        if not lo <= len(nums) <= hi:
            raise SystemExit(f"{key}: '{part.strip()}' needs {lo}..{hi} numbers")
        if op in "LO" and len(nums) == hi - 1:
            nums.append(1.0)
        if op == "A" and len(nums) == 5:
            nums.append(1.0)
        steps.append((op, nums))
    return steps


def f(v: float) -> str:
    s = f"{v:.3f}".rstrip("0").rstrip(".")
    return s if s not in ("-0", "") else "0"


def cf(v: float) -> str:
    s = f(v)
    return (s if "." in s else s + ".0") + "F"


def existing_keys() -> set[str]:
    kt = (ROOT / "android/app/src/main/kotlin/org/wse2/android/launcher/TouchIcons.kt").read_text(encoding="utf-8")
    return set(re.findall(r'BuiltinTouchIcon\("([a-z_0-9]+)"', kt))


def xml_escape(s: str) -> str:
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("'", "\\'").replace('"', '\\"')


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(text.encode("utf-8"))  # LF, as the repo keeps it


def main() -> int:
    seen = existing_keys()
    parsed = []
    for key, cat, labels, steps in ICONS:
        if key in seen:
            raise SystemExit(f"{key}: already a built-in icon")
        if len(labels) != len(LANGS):
            raise SystemExit(f"{key}: {len(labels)} labels, want {len(LANGS)}")
        seen.add(key)
        parsed.append((key, cat, labels, parse_steps(key, steps)))

    hdr = ["// Generated by tools/gen_touch_icons_extra.py: do not edit; change the table there.",
           "// The extra touch-control icons (Shinobi and More), drawn by `emit_touch_icon`.",
           "#pragma once", "", "#include <cstdint>", "#include <string_view>", "",
           "namespace wse::platform::touch_icon_extra {", "",
           "struct Step {", "    char op;  // L line, T triangle, R rect, D dot, O ring, A arc, C chevron",
           "    float v[6];", "};", "",
           "struct Icon {", "    std::string_view name;", "    const Step* steps;", "    std::uint8_t count;", "};", ""]
    for key, _, _, steps in parsed:
        rows = ", ".join("{'" + op + "', {" + ", ".join(cf(x) for x in (nums + [0.0] * (6 - len(nums)))) + "}}"
                         for op, nums in steps)
        hdr.append(f"inline constexpr Step k_{key}[] = {{{rows}}};")
    hdr += ["", f"inline constexpr Icon kIcons[{len(parsed)}] = {{"]
    hdr += [f'    {{"{key}", k_{key}, {len(steps)}}},' for key, _, _, steps in parsed]
    hdr += ["};", "", "}  // namespace wse::platform::touch_icon_extra", ""]
    write(ROOT / "engine/include/wse/platform/touch_icons_extra.h", "\n".join(hdr))

    kt = ["// Generated by tools/gen_touch_icons_extra.py: do not edit; change the table there.",
          "package org.wse2.android.launcher", "", "import org.wse2.android.R", "",
          "/** The extra touch-control icons, the same steps the in-game overlay draws (touch_icons_extra.h). */",
          "object TouchIconExtras {",
          "    val ICONS: List<BuiltinTouchIcon> = listOf("]
    kt += [f"        BuiltinTouchIcon(\"{key}\", R.string.icon_x_{key}, TouchIconCategory.{cat})," for key, cat, _, _ in parsed]
    kt += ["    )", "",
           "    // Per icon: op code ('L','T','R','D','O','A','C') then six numbers, per step.",
           "    val STEPS: Map<String, FloatArray> = mapOf("]
    for key, _, _, steps in parsed:
        nums = []
        for op, v in steps:
            nums.append(f"{ord(op)}f")
            nums += [f(x) + "f" for x in (v + [0.0] * (6 - len(v)))]
        kt.append(f"        \"{key}\" to floatArrayOf({', '.join(nums)}),")
    kt += ["    )", "}", ""]
    write(ROOT / "android/app/src/main/kotlin/org/wse2/android/launcher/TouchIconsExtra.kt", "\n".join(kt))

    for li, lang in enumerate(LANGS):
        xml = ['<?xml version="1.0" encoding="utf-8"?>',
               "<!-- Generated by tools/gen_touch_icons_extra.py: do not edit; change the table there. -->",
               "<resources>"]
        for _, (res, names) in CATEGORIES.items():
            xml.append(f'    <string name="{res}">{xml_escape(names[li])}</string>')
        for key, _, labels, _ in parsed:
            xml.append(f'    <string name="icon_x_{key}">{xml_escape(labels[li])}</string>')
        xml += ["</resources>", ""]
        write(ROOT / f"android/app/src/main/res/{lang}/strings_touch_icons_extra.xml", "\n".join(xml))
    print(f"{len(parsed)} icons ({sum(1 for p in parsed if p[1] == 'SHINOBI')} Shinobi)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
