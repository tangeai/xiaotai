"""Data-driven Cyber Pixel-Art Aquarium Sprite Pack (SPK1).

Generates a compact binary SPK1 asset (and optional Lua chunk) containing
4-bit indexed-palette pixel-art sprites, ocean gradient bands, per-device
static scenery placements, and generic dynamic rules. Zero aquarium art or
layout logic lives in C.
"""
from pathlib import Path
import struct
import sys


def pack_frames(frames, palette_chars):
    """Pack ASCII pixel-art frames into 4-bit nibbles (high nibble = even x)."""
    h = len(frames[0])
    w = len(frames[0][0])
    out = bytearray()
    for grid in frames:
        assert len(grid) == h, f"frame height mismatch: {len(grid)} != {h}"
        for row in grid:
            assert len(row) == w, f"frame width mismatch: {len(row)} != {w}"
            for x in range(0, w, 2):
                hi = palette_chars[row[x]]
                lo = palette_chars[row[x + 1]] if x + 1 < w else 0
                out.append(((hi & 0xF) << 4) | (lo & 0xF))
    return w, h, len(frames), bytes(out)


def make_fish_frames():
    """22x14 cute pixel-art fish template (facing right), 3-frame tail wag."""
    # Characters:
    # '.'=0 transparent, 'k'=1 outline, 'd'=2 dark body, 'b'=3 main body,
    # 'l'=4 highlight, 's'=5 stripe/accent, 'f'=6 fin, 'g'=7 fin highlight,
    # 'w'=8 eye white, 'e'=9 eye pupil
    f0 = [
        "........kkkkk.........",
        "......kkggggfkk.......",
        ".....kffllllllkk......",
        ".kkk..klllbbbllbk.....",
        "kffk.kllbsbbbsbwbk....",
        "kfgkkklbbsbbbsbwek....",
        "kfgkklbbbsbbbsbbbk....",
        "kfgkkklbbsbbbsbbbk....",
        "kffk.kdbbsbbbsbbk.....",
        ".kkk..kddbbbbddk......",
        "......kkddffddk.......",
        ".......kkffgkk........",
        ".........kkk..........",
        "......................",
    ]
    f1 = [
        "........kkkkk.........",
        "......kkfggggkk.......",
        ".....kffllllllkk......",
        "kk....klllbbbllbk.....",
        "kffk.kllbsbbbsbwbk....",
        "kfgkkklbbsbbbsbwek....",
        "kfgkklbbbsbbbsbbbk....",
        "kffkkklbbsbbbsbbbk....",
        ".kkk.kdbbsbbbsbbk.....",
        "......kddbbbbddk......",
        "......kkddffddk.......",
        ".......kkffgkk........",
        ".........kkk..........",
        "......................",
    ]
    f2 = [
        "........kkkkk.........",
        "......kkggggfkk.......",
        ".....kffllllllkk......",
        "......klllbbbllbk.....",
        ".kkk.kllbsbbbsbwbk....",
        "kffkkklbbsbbbsbwek....",
        "kfgkklbbbsbbbsbbbk....",
        "kfgkkklbbsbbbsbbbk....",
        "kffk.kdbbsbbbsbbk.....",
        "kk....kddbbbbddk......",
        "......kkddffddk.......",
        ".......kkffgkk........",
        ".........kkk..........",
        "......................",
    ]
    return [f0, f1, f2]

def make_speech_bubbles():
    """Two bright rings travel up and away from the speaker's mouth."""
    frames = []
    for phase in range(3):
        grid = [list("..........") for _ in range(11)]
        for x, y, ring in ((phase, 8 - phase, (".w.", "c.c", ".c.")),
                           (4 + phase, 4 - phase, (".ww.", "c..w", "c..c", ".cc."))):
            for row, pixels in enumerate(ring, y):
                grid[row][x:x + len(pixels)] = pixels
        frames.append(["".join(row) for row in grid])
    return frames


def make_crab_frames():
    """14x9 cute pixel crab, 2-frame walk & claw wave."""
    f0 = [
        ".kk........kk.",
        "krrk.k..k.krrk",
        "krrk.w..w.krrk",
        ".kk.krrrrk.kk.",
        "..kkrrrrrrkk..",
        "..krrlrrlrrk..",
        ".k.kddddddk.k.",
        "k..k..kk..k..k",
        "...k......k...",
    ]
    f1 = [
        "kk..........kk",
        "krrk.k..k.krrk",
        ".kk..w..w..kk.",
        "..k.krrrrk.k..",
        "..kkrrrrrrkk..",
        "..krrlrrlrrk..",
        "..kkddddddkk..",
        ".k..k.kk.k..k.",
        ".k........k...",
    ]
    return [f0, f1]


def make_rockery():
    """24x14 layered pixel rockery."""
    return [[
        "........kkkkk...........",
        "......kkllllskk.........",
        ".....kllssssssdk........",
        "....klsstssssddk..kkk...",
        "...klsssdssssddk.kllsk..",
        "..kllssddssssddkkllssdk.",
        ".kllssddssssddkklssdddk.",
        ".klssdddsssdddkklssdddk.",
        "kllssddssssdddkllssddddk",
        "klssdddssssdddkllssddddk",
        "ksssdddssssddddlsssddddk",
        "kddddddssssddddddddddddk",
        "kddddddddddddddddddddddk",
        ".kkkkkkkkkkkkkkkkkkkkkk.",
    ]]


def make_coral():
    """14x14 branching reef coral."""
    return [[
        "....kk...kk...",
        "...kppk.kppk..",
        ".kkpqqpkkppk..",
        "kppkpppkpqqpk.",
        "kpqpkppkkppk..",
        ".kppkppkppk...",
        "..kppkpppk.kk.",
        "..kddpppk.kttk",
        "...kddppkktttk",
        "...kddppktttk.",
        "....kddppttk..",
        "....kddpdtk...",
        "...kdddddtk...",
        "...kkkkkkkk...",
    ]]


def make_castle():
    """18x18 mini sunken pixel castle with golden pennant."""
    return [[
        "........kg........",
        "........kggk......",
        "........kg........",
        "..kk..kk..kk..kk..",
        "..ksk.ksk.ksk.ksk.",
        "..kskkkskkkskkksk.",
        "..kllssssssssssdk.",
        "..klsdsssssssdssk.",
        "..kllssssssssssdk.",
        "..klsssskkkksssdk.",
        "..klssskooooKssdk.",
        "..klssskooookssdk.",
        "..kllsskoooookddk.",
        "..klssskooookdddk.",
        ".kllssskooookddddk",
        ".klsssskooookddddk",
        ".kddddskooookddddk",
        ".kkkkkkkkkkkkkkkk.",
    ]]


def make_seaweed(height):
    """8xH pixel seaweed frond."""
    rows = []
    for y in range(height):
        phase = (y // 2) % 4
        if y == 0:
            rows.append("...kk...")
        elif y == 1:
            rows.append("..kllk..")
        elif phase == 0:
            rows.append("..klgk..")
        elif phase == 1:
            rows.append(".klggdk.")
        elif phase == 2:
            rows.append("..kgdk..")
        else:
            rows.append("..kgglk.")
    return [rows]


def make_bubble():
    """5x5 subtle pixel bubble."""
    return [[
        ".ccc.",
        "cw..c",
        "c...c",
        "c...c",
        ".ccc.",
    ]]


def make_pellet():
    """5x5 golden food pellet."""
    return [[
        ".kkk.",
        "kllgk",
        "klggk",
        "kggdk",
        ".kkk.",
    ]]


def build_pack():
    """Build the SPK1 binary cyber pixel-art aquarium pack."""
    # Deep-blue banded ocean gradient + warm sandy seabed (304x192)
    bg_bands = [
        (0,   26, 0x134D76),
        (26,  26, 0x0F3E64),
        (52,  26, 0x0C3152),
        (78,  28, 0x092542),
        (106, 26, 0x071C34),
        (132, 26, 0x061528),
        (158, 10, 0xC69C5E),
        (168, 12, 0xAA8048),
        (180, 12, 0x8A6434),
    ]

    fish_frames = make_fish_frames()
    fish_cmap = {'.': 0, 'k': 1, 'd': 2, 'b': 3, 'l': 4, 's': 5, 'f': 6, 'g': 7, 'w': 8, 'e': 9}

    # 3 distinct cute pixel-art fish species
    pal_clown = [0x000000, 0x0A1628, 0xC42E12, 0xFF5A26, 0xFF944C, 0xF8FCFF, 0xE63C14, 0xFFB870, 0xFFFFFF, 0x0D1B2A]
    pal_mint  = [0x000000, 0x081C2C, 0x129892, 0x2CEAD0, 0x98FFF2, 0x52C8FF, 0x1E7EFF, 0x72D2FF, 0xFFFFFF, 0x0B1A28]
    pal_koi   = [0x000000, 0x1A0E28, 0xA82E8A, 0xF062C4, 0xFFA8EC, 0xFFD84A, 0xFF2882, 0xFF84C2, 0xFFFFFF, 0x160C24]

    crab_cmap = {'.': 0, 'k': 1, 'r': 2, 'l': 3, 'd': 4, 'w': 5}
    pal_crab  = [0x000000, 0x260C0C, 0xF24432, 0xFF8266, 0xB42018, 0xFFFFFF]

    rock_cmap = {'.': 0, 'k': 1, 'd': 2, 's': 3, 'l': 4, 't': 5}
    pal_rock  = [0x000000, 0x0B1824, 0x243E4E, 0x3A5E70, 0x5C889C, 0x4C7688]

    coral_cmap = {'.': 0, 'k': 1, 'd': 2, 'p': 3, 'q': 4, 't': 5}
    pal_coral  = [0x000000, 0x1C0E24, 0xB22A64, 0xFF5599, 0xFF99C8, 0x2ED8C0]

    castle_cmap = {'.': 0, 'k': 1, 'd': 2, 's': 3, 'l': 4, 'o': 5, 'g': 6, 'K': 1}
    pal_castle  = [0x000000, 0x101C2C, 0x485A6E, 0x6A7E96, 0x92A8C2, 0x142234, 0xFFD448]

    weed_cmap = {'.': 0, 'k': 1, 'd': 2, 'g': 3, 'l': 4}
    pal_weed1 = [0x000000, 0x08261E, 0x166848, 0x2EA86E, 0x6AE6A0]
    pal_weed2 = [0x000000, 0x082622, 0x1B7C5C, 0x3EC488, 0x86F4BC]

    bub_cmap = {'.': 0, 'c': 1, 'w': 2}
    pal_bub  = [0x000000, 0x4EA6C8, 0xD8F8FF]
    pal_speech = [0x000000, 0x6EE9FF, 0xE7FFFF]

    pel_cmap = {'.': 0, 'k': 1, 'd': 2, 'g': 3, 'l': 4}
    pal_pel  = [0x000000, 0x5A3408, 0xD4821A, 0xFFBA38, 0xFFF098]

    sprites = [
        (pal_clown,  pack_frames(fish_frames, fish_cmap)),      # 0: Clownfish
        (pal_mint,   pack_frames(fish_frames, fish_cmap)),      # 1: Mint Neon
        (pal_koi,    pack_frames(fish_frames, fish_cmap)),      # 2: Orchid Koi
        (pal_crab,   pack_frames(make_crab_frames(), crab_cmap)),# 3: Crab
        (pal_rock,   pack_frames(make_rockery(), rock_cmap)),   # 4: Rockery
        (pal_coral,  pack_frames(make_coral(), coral_cmap)),    # 5: Coral
        (pal_castle, pack_frames(make_castle(), castle_cmap)),  # 6: Mini Castle
        (pal_weed1,  pack_frames(make_seaweed(24), weed_cmap)), # 7: Tall Seaweed
        (pal_weed2,  pack_frames(make_seaweed(16), weed_cmap)), # 8: Med Seaweed
        (pal_bub,    pack_frames(make_bubble(), bub_cmap)),     # 9: Bubble
        (pal_pel,    pack_frames(make_pellet(), pel_cmap)),     # 10: Pellet
        (pal_speech, pack_frames(make_speech_bubbles(), bub_cmap)), # 11: Speech bubbles
    ]

    # 4 per-device scenery variants (bits 0..3): rockery, coral, castle, varied seaweed
    # Tuple: (variant_mask, sprite_id, x, y, frame, scale_q4, flip_x) where 16=1.0x, 32=2.0x
    static_places = [
        # Variant 0 (bit 0 = 0x01): Left rockery + center castle + right coral + varied weeds
        (0x01, 7, 14,  112, 0, 32, 0),
        (0x01, 8, 52,  128, 0, 28, 1),
        (0x01, 4, 24,  134, 0, 32, 0),
        (0x01, 6, 126, 124, 0, 32, 0),
        (0x01, 7, 212, 108, 0, 36, 1),
        (0x01, 5, 244, 134, 0, 32, 0),
        (0x01, 8, 276, 128, 0, 32, 0),

        # Variant 1 (bit 1 = 0x02, e.g. 21201): Left castle + center coral & rockery + tall right weeds
        (0x02, 8, 12,  128, 0, 32, 0),
        (0x02, 6, 36,  124, 0, 32, 0),
        (0x02, 7, 94,  106, 0, 36, 1),
        (0x02, 4, 142, 134, 0, 32, 1),
        (0x02, 5, 184, 134, 0, 32, 0),
        (0x02, 7, 242, 112, 0, 32, 0),
        (0x02, 8, 272, 130, 0, 28, 1),

        # Variant 2 (bit 2 = 0x04): Twin rockery + left coral + right castle + clustered weeds
        (0x04, 5, 18,  134, 0, 32, 0),
        (0x04, 7, 48,  108, 0, 36, 0),
        (0x04, 4, 96,  134, 0, 32, 0),
        (0x04, 8, 152, 128, 0, 32, 1),
        (0x04, 4, 186, 134, 0, 32, 1),
        (0x04, 6, 238, 124, 0, 32, 0),
        (0x04, 7, 278, 112, 0, 32, 1),

        # Variant 3 (bit 3 = 0x08, e.g. 31201): Left coral + center-left rockery + right castle + asymmetric weeds
        (0x08, 7, 16,  106, 0, 36, 1),
        (0x08, 5, 42,  134, 0, 32, 1),
        (0x08, 4, 92,  134, 0, 32, 0),
        (0x08, 8, 148, 130, 0, 28, 0),
        (0x08, 7, 196, 112, 0, 32, 0),
        (0x08, 6, 224, 124, 0, 32, 0),
        (0x08, 8, 274, 126, 0, 34, 1),
    ]

    # Dynamic rules: (kind, variant_mask, sprite_id, species_count, species_bias, scale_q4,
    #                 word_a, word_b, word_c, word_d, p0, p1, p2, p3, frame_ms)
    # kind: 1=WORD_TRACK (p0=growth_word, p1=growth_q4_max, p2=species_step_q4, p3=vis_mask),
    #       2=WANDER, 3=RISE, 4=PACKED_POS, 5=WORD_VARIANT (selector word in species_bias),
    #       6=SPRITE_ANCHOR (parent rule, activity word, anchor x/y and threshold)
    dyn_rules = [
        # 4 subtle rising pixel bubbles (1.0x = 16)
        (3, 0x0F, 9, 1, 0, 16, 1, 0, 0, 0,  44, 18, 148, 18, 200),
        (3, 0x0F, 9, 1, 0, 16, 3, 0, 0, 0, 118, 22, 144, 14, 200),
        (3, 0x0F, 9, 1, 0, 16, 5, 0, 0, 0, 206, 16, 150, 20, 200),
        (3, 0x0F, 9, 1, 0, 16, 7, 0, 0, 0, 268, 24, 142, 16, 200),
        # Local food pellets (words 8..10) + visitor pellet (word 31), 1.25x = 20
        (4, 0x0F, 10, 1, 0, 20, 8, 10, 0, 0, 0, 0, 0, 0, 200),
        (4, 0x0F, 10, 1, 0, 20, 31, 31, 0, 0, 0, 0, 0, 0, 200),
        # 1-2 cute pixel crabs patrolling the sand bottom (different sizes: 2.0x=32 & 1.625x=26)
        (2, 0x0F, 3, 1, 0, 32, 0, 0, 0, 0,  20, 140, 162, 14, 220),
        (2, 0x0A, 3, 1, 0, 26, 5, 0, 0, 0, 164, 262, 168, 12, 240),
        # Local fish: presentation x/dir, owner species, local growth.
        (5, 0x0F, 0, 3, 52, 42, 54, 2, 55, 255, 42, 12, 6, 0, 140),
        # Remote fish: presentation x/dir, peer species and growth, visibility flag.
        (5, 0x0F, 0, 3, 47, 42, 56, 38, 57, 46, 40, 12, 6, 1, 140),
        # Fish atlas mouth pixel (17,8), mirrored with the parent instance.
        (6, 0x0F, 11, 1, 0, 20, 8, 59, 0, 0, 17, 8, 0, 32, 110),
        (6, 0x0F, 11, 1, 0, 20, 9, 60, 0, 0, 17, 8, 0, 32, 110),
    ]

    out = bytearray()
    out += b"SPK1"
    out += struct.pack("<BBBBBBBB", 1, len(sprites), len(bg_bands),
                       len(static_places), 4, len(dyn_rules), 54, 0)
    for y, h, color in bg_bands:
        out += struct.pack("<hhI", y, h, color)
    for pal, (w, h, frames, nibbles) in sprites:
        out += struct.pack("<BBBB", w, h, frames, len(pal))
        for c in pal:
            out += struct.pack("<I", c)
        out += nibbles
    for vmask, sid, x, y, frame, scale, flip in static_places:
        out += struct.pack("<BBhhBBBB", vmask, sid, x, y, frame, scale, flip, 0)
    for r in dyn_rules:
        out += struct.pack("<BBBBBBBBBBhhhhH", *r)
    return bytes(out)


def write_lua_asset(path, data):
    Path(path).write_text('return "' + "".join(f"\\{b:03d}" for b in data) + '"\n')


if __name__ == "__main__":
    blob = build_pack()
    if len(sys.argv) >= 3 and sys.argv[1] == "--lua-asset":
        write_lua_asset(sys.argv[2], blob)
    elif len(sys.argv) >= 3 and sys.argv[1] == "--raw":
        Path(sys.argv[2]).write_bytes(blob)
    else:
        print(f"SPK1 cyber aquarium pack: {len(blob)} bytes")
