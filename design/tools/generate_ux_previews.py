from __future__ import annotations

import base64
import json
from functools import cache
from html import escape
from pathlib import Path


DESIGN = Path(__file__).resolve().parents[1]
TOKENS = json.loads(DESIGN.joinpath("tokens/toneferry-tokens.json").read_text(encoding="utf-8"))
TYPE = TOKENS["typeScale"]
WIDTH, HEIGHT = 1440, 900
NAV_WIDTH, HEADER_HEIGHT, PLAYER_TOP = 216, 56, 812
CONTENT_X, CONTENT_RIGHT = 252, 1404
FONT = "Inter, Noto Sans CJK SC, Noto Sans SC, sans-serif"

ICONS = {
    "home": '<path d="m3 10 9-7 9 7v9a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2zM9 21v-7h6v7"/>',
    "search": '<circle cx="10.5" cy="10.5" r="6.5"/><path d="m16 16 4 4"/>',
    "roaming": '<circle cx="12" cy="12" r="9"/><path d="m15.5 8.5-2 5-5 2 2-5z"/>',
    "queue": '<path d="M4 6h16M4 12h16M4 18h9m5-3v6m-3-3h6"/>',
    "list": '<path d="M4 6h16M4 12h16M4 18h16"/>',
    "heart": '<path d="M20.8 8.6c0 4.7-8.8 10.2-8.8 10.2S3.2 13.3 3.2 8.6c0-4.4 6-5.7 8.8-1.9 2.8-3.8 8.8-2.5 8.8 1.9Z"/>',
    "settings": '<path d="M4 7h3m5 0h8M4 17h9m5 0h2"/><circle cx="9.5" cy="7" r="2.5"/><circle cx="15.5" cy="17" r="2.5"/>',
    "folder": '<path d="M3 7.5v11h18V9H11L9 6H4a1 1 0 0 0-1 1.5Z"/>',
    "music": '<path d="M9 18V6l10-2v12M9 10l10-2"/><ellipse cx="6.5" cy="18" rx="2.5" ry="2"/><ellipse cx="16.5" cy="16" rx="2.5" ry="2"/>',
    "play": '<path d="M8 4.5v15l12-7.5z" fill="currentColor" stroke="none"/>',
    "previous": '<path d="M19 5 8 12l11 7zM5 5h2v14H5z" fill="currentColor" stroke="none"/>',
    "next": '<path d="m5 5 11 7-11 7zM17 5h2v14h-2z" fill="currentColor" stroke="none"/>',
    "shuffle": '<path d="M3 6h2c4 0 6 12 10 12h5m-3-3 3 3-3 3M3 18h2c1.5 0 3-2 4-4m3-4c1-2 2-4 4-4h4m-3-3 3 3-3 3"/>',
    "repeat": '<path d="M4 10V8a3 3 0 0 1 3-3h13m-3-3 3 3-3 3m3 6v2a3 3 0 0 1-3 3H4m3-3-3 3 3 3"/>',
    "volume": '<path d="M3 10h4l5-4v12l-5-4H3zm12.5.2a3 3 0 0 1 0 3.6M18.5 7a7 7 0 0 1 0 10"/>',
    "device": '<rect x="3" y="4" width="18" height="12" rx="2"/><path d="M9 20h6m-3-4v4"/>',
    "expand": '<path d="M9 4H4v5m11-5h5v5m0 6v5h-5M4 15v5h5"/>',
    "more": '<circle cx="5" cy="12" r="1"/><circle cx="12" cy="12" r="1"/><circle cx="19" cy="12" r="1"/>',
    "left": '<path d="m14 6-6 6 6 6"/>',
    "right": '<path d="m10 6 6 6-6 6"/>',
    "spark": '<path d="M12 2c0 6 4 10 10 10-6 0-10 4-10 10 0-6-4-10-10-10 6 0 10-4 10-10z"/>',
    "moon": '<path d="M21 14a9 9 0 1 1-11-11 8 8 0 0 0 11 11Z"/>',
    "sun": '<circle cx="12" cy="12" r="4"/><path d="M12 2v2m0 16v2M2 12h2m16 0h2M5 5l1.5 1.5m11 11L19 19M5 19l1.5-1.5m11-11L19 5"/>',
    "headphones": '<path d="M4 14v-2a8 8 0 0 1 16 0v2M4 14h3v6H4zm13 0h3v6h-3z"/>',
    "bolt": '<path d="M13 2 5 14h6l-1 8 9-12h-6z"/>',
    "check": '<path d="m5 12 4 4L19 6"/>',
}

TRACKS = (
    ("晚风里的城市", "ToneFerry Sessions", "城市来信", "city"),
    ("晨光漫游", "岛屿来信", "日出之前", "dawn"),
    ("专注工作流", "林间声景", "安静时刻", "forest"),
)


def _text(
    x: int, y: int, label: str, fill: str, *, size: int = TYPE["body"],
    weight: int = 450, anchor: str = "start",
) -> str:
    return (
        f'<text x="{x}" y="{y}" font-size="{size}" font-weight="{weight}" '
        f'text-anchor="{anchor}" fill="{fill}">{escape(label)}</text>'
    )


def _rect(
    x: int, y: int, w: int, h: int, fill: str, *, radius: int = 0,
    border: str = "none", opacity: float = 1,
) -> str:
    return (
        f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{radius}" '
        f'fill="{fill}" fill-opacity="{opacity}" stroke="{border}"/>'
    )


def _icon(name: str, x: int, y: int, color: str, size: int = 18) -> str:
    return (
        f'<svg x="{x}" y="{y}" width="{size}" height="{size}" viewBox="0 0 24 24" '
        f'fill="none" color="{color}" stroke="{color}" stroke-width="1.7" '
        f'stroke-linecap="round" stroke-linejoin="round">{ICONS[name]}</svg>'
    )


@cache
def _asset_uri(filename: Path, media_type: str) -> str:
    content = base64.b64encode(filename.read_bytes()).decode("ascii")
    return f"data:{media_type};base64,{content}"


def _art(name: str, x: int, y: int, w: int, h: int, radius: int) -> str:
    clip_id = f"art-{x}-{y}"
    uri = _asset_uri(DESIGN / "art" / f"{name}.jpg", "image/jpeg")
    return (
        f'<defs><clipPath id="{clip_id}">{_rect(x, y, w, h, "white", radius=radius)}</clipPath></defs>'
        f'<image x="{x}" y="{y}" width="{w}" height="{h}" preserveAspectRatio="xMidYMid slice" '
        f'clip-path="url(#{clip_id})" xlink:href="{uri}"/>'
    )


def _canvas(title: str, bg: str) -> list[str]:
    return [
        '<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" '
        f'width="{WIDTH}" height="{HEIGHT}" viewBox="0 0 {WIDTH} {HEIGHT}" '
        f'font-family="{FONT}" role="img" aria-labelledby="title">',
        f'<title id="title">{escape(title)}</title>',
        _rect(0, 0, WIDTH, HEIGHT, bg),
    ]


def _choice(t: dict[str, str], x: int, y: int, w: int, label: str, *, primary: bool = False, symbol: str = "") -> str:
    bg = t["accentText"] if primary else t["surface"]
    fg = t["onAccent"] if primary else t["textPrimary"]
    border = bg if primary else t["border"]
    return (
        _rect(x, y, w, 38, bg, radius=10, border=border)
        + (_icon(symbol, x + 12, y + 10, fg) if symbol else "")
        + _text(x + w // 2 + (10 if symbol else 0), y + 24, label, fg, weight=680, anchor="middle")
    )


def _toolbar(t: dict[str, str], *, query: str = "", focused: bool = False) -> str:
    logo = _asset_uri(DESIGN.parent / "assets/branding/toneferry-icon.svg", "image/svg+xml")
    return (
        _rect(0, 0, WIDTH, HEADER_HEIGHT, t["surface"], opacity=0.96, border=t["border"])
        + f'<image x="24" y="14" width="28" height="28" xlink:href="{logo}"/>'
        + _text(62, 35, "ToneFerry", t["textPrimary"], size=17, weight=720)
        + (_rect(498, 8, 444, 40, t["focusRing"], radius=12) if focused else "")
        + _rect(500, 10, 440, 36, t["elevatedSurface"], radius=10, border=t["border"])
        + _icon("search", 512, 19, t["textSecondary"])
        + _text(540, 33, query or "搜索歌曲、歌手或专辑", t["textPrimary"] if query else t["textSecondary"])
        + _rect(878, 18, 52, 20, t["surface"], radius=6, border=t["border"])
        + _text(904, 32, "Ctrl K", t["textSecondary"], size=11, anchor="middle")
        + _icon("more", 1376, 19, t["textPrimary"])
    )


def _nav(t: dict[str, str], selected: str) -> str:
    out = [_rect(0, HEADER_HEIGHT, NAV_WIDTH, PLAYER_TOP - HEADER_HEIGHT, t["surface"], border=t["border"])]
    entries = (("首页", "home"), ("搜索", "search"), ("漫游", "roaming"), ("队列", "queue"), ("收藏", "heart"), ("设置", "settings"))
    for index, (label, symbol) in enumerate(entries):
        y = 78 + index * 46
        active = label == selected
        fg = t["accentText"] if active else t["textSecondary"]
        if active:
            out.extend([
                _rect(12, y, 192, 42, t["accent"], radius=10, opacity=0.1),
                _rect(12, y + 10, 3, 22, t["accent"], radius=2),
            ])
        out.extend([_icon(symbol, 24, y + 12, fg), _text(54, y + 26, label, fg, weight=680 if active else 500)])
    out.extend([
        _rect(12, 740, 192, 1, t["border"]), _icon("device", 24, 758, t["textSecondary"]),
        _text(54, 772, "管理音源", t["textSecondary"]),
    ])
    return "".join(out)


def _transport(t: dict[str, str], *, stage: bool = False, use_art: bool = False) -> str:
    ink, secondary = t["textPrimary"], t["textSecondary"]
    surface, accent = t["surface"], t["accent"]
    out = [
        _rect(0, PLAYER_TOP, WIDTH, HEIGHT - PLAYER_TOP, surface, border=t["border"], opacity=0.96),
        _art("city", 24, 832, 48, 48, 8) if use_art else _rect(24, 832, 48, 48, t["elevatedSurface"], radius=8),
        _text(82, 851, "晚风里的城市", ink, weight=700), _text(82, 870, "ToneFerry Sessions · 本地音源", secondary, size=12),
    ]
    if not use_art:
        out.append(_icon("music", 38, 846, secondary, 20))
    if not stage:
        out.append(_icon("heart", 282, 847, secondary))
    for name, x in (("shuffle", 618), ("previous", 660), ("next", 762), ("repeat", 804)):
        out.append(_icon(name, x, 829, ink))
    out += [
        _rect(700, 818, 40, 40, ink, radius=20), _icon("play", 710, 828, surface, 20),
        _text(394, 877, "01:35", secondary, size=11, anchor="end"),
        _rect(404, 869, 632, 4, secondary, radius=2, opacity=0.32),
        _rect(404, 869, 238, 4, accent, radius=2),
        f'<circle cx="642" cy="871" r="5" fill="{surface}" stroke="{t["accentText"]}" stroke-width="2"/>',
        _text(1046, 877, "04:12", secondary, size=11),
        _icon("volume", 1160, 847, ink), _rect(1186, 854, 88, 4, secondary, radius=2, opacity=0.32),
        _rect(1186, 854, 63, 4, accent, radius=2),
        f'<circle cx="1249" cy="856" r="5" fill="{surface}" stroke="{t["accentText"]}" stroke-width="2"/>',
        _icon("settings" if stage else "device", 1286, 847, ink),
        _icon("queue", 1376, 847, ink),
    ]
    if not stage:
        out.append(_icon("expand", 1331, 847, ink))
    return "".join(out)


def _workspace(
    t: dict[str, str], page: str, *, selected: str = "", query: str = "", focused: bool = False,
) -> list[str]:
    return _canvas(f"ToneFerry {page}", t["background"]) + [
        _nav(t, selected or page), _toolbar(t, query=query, focused=focused),
        _text(CONTENT_X, 107, page, t["textPrimary"], size=TYPE["headline"], weight=740),
    ]


def _home(t: dict[str, str], *, dropdown: bool = False) -> list[str]:
    x, right, y = CONTENT_X, CONTENT_RIGHT, 128
    ink, muted, surface = t["textPrimary"], t["textSecondary"], t["surface"]
    out = _workspace(t, "首页", query="晚风" if dropdown else "", focused=dropdown)
    out += [
        _rect(x, y, right - x, 232, surface, radius=16, border=t["border"]),
        _art("city", x + 428, y, right - x - 428, 232, 16),
        f'<defs><linearGradient id="hero-fade"><stop offset=".05" stop-color="{surface}"/><stop offset=".25" stop-color="{surface}" stop-opacity=".72"/><stop offset=".62" stop-color="{surface}" stop-opacity="0"/></linearGradient></defs>',
        _rect(x + 425, y, right - x - 425, 232, "url(#hero-fade)", radius=16),
        _text(x + 32, y + 64, "当前队列", muted, size=12),
        _text(x + 32, y + 109, TRACKS[0][0], ink, size=36, weight=750),
        _text(x + 32, y + 137, f"{TRACKS[0][1]} · 本地音源", muted),
        _choice(t, x + 32, y + 157, 116, "继续上次", primary=True, symbol="play"),
        _choice(t, x + 158, y + 157, 116, "打开文件", symbol="folder"),
        _text(x, 404, "最近播放", ink, size=20, weight=720),
        _text(right - 26, 404, "查看队列", t["accentText"], weight=680, anchor="end"),
        _icon("right", right - 19, 391, t["accentText"], 16),
    ]
    for index, (title, artist, _, art) in enumerate(TRACKS):
        left = x + index * 389
        out += [
            _rect(left, 420, 374, 198, surface, radius=16, border=t["border"]),
            _art(art, left + 10, 430, 354, 132, 10),
            _rect(left + 324, 522, 32, 32, "white", radius=16),
            _icon("play", left + 331, 529, "#10233D"),
            _text(left + 13, 587, title, ink, weight=700),
            _text(left + 13, 607, artist, muted, size=12),
        ]
    out += [
        _text(x, 662, "音源状态", ink, size=20, weight=720),
        _rect(x, 678, right - x, 112, surface, radius=16, border=t["border"]),
        _rect(x, 734, right - x, 1, t["border"]),
        f'<circle cx="{x + 19}" cy="706" r="4" fill="{t["accent"]}"/>',
        _text(x + 35, 704, "本地音源", ink, weight=700),
        _text(x + 35, 722, "可用", muted, size=12),
        _text(x + 35, 760, "参考在线音源", ink, weight=700),
        _text(x + 35, 778, "尚未添加", muted, size=12),
        _text(right - 18, 766, "添加音源", t["accentText"], weight=680, anchor="end"),
        _transport(t, use_art=True),
    ]
    if dropdown:
        # The popover is the last layer so the underlying workspace cannot cover options.
        out += [
            _rect(499, 55, 442, 139, t["scrim"][:7], radius=17, opacity=0.12),
            _rect(500, 54, 440, 136, surface, radius=16, border=t["border"]),
            _text(520, 79, "本地匹配", muted, size=12),
            _rect(508, 88, 424, 48, t["elevatedSurface"], radius=8),
            _rect(508, 98, 3, 28, t["accent"], radius=2),
            _icon("music", 521, 102, t["accentText"]),
            _text(549, 108, TRACKS[0][0], ink, weight=700),
            _text(549, 126, f"{TRACKS[0][1]} · 队列", muted, size=12),
            _rect(508, 145, 424, 1, t["border"]),
            _text(520, 171, "Enter  搜索歌曲", muted, size=12),
        ]
    return out


def _search(t: dict[str, str]) -> list[str]:
    x = CONTENT_X
    ink, muted, accent = t["textPrimary"], t["textSecondary"], t["accentText"]
    out = _workspace(t, "搜索结果", selected="搜索", query="晚风")
    out += [
        _text(x, 132, "“晚风” · 找到 1 首，来自 1 个音源", muted),
        _text(x, 180, "歌曲", ink, size=20, weight=700),
        _rect(x, 194, 850, 64, t["surface"], radius=16, border=t["border"]),
        _rect(x + 4, 198, 842, 56, t["accent"], radius=10, opacity=0.09),
        _art("city", x + 15, 206, 40, 40, 8),
        _text(x + 65, 222, TRACKS[0][0], ink, weight=700),
        _text(x + 65, 241, f"当前曲目 · {TRACKS[0][1]} · {TRACKS[0][2]}", muted, size=12),
        _text(976, 232, "本地音源", muted, anchor="end", size=12),
        _icon("next", 998, 217, ink), _icon("queue", 1032, 217, ink), _icon("heart", 1066, 217, ink),
        _rect(1124, 156, 280, 201, t["surface"], radius=16, border=t["border"]),
        _text(1142, 188, "来源状态", ink, size=20, weight=700),
        _rect(1142, 202, 244, 136, t["surface"], radius=12, border=t["border"]),
        _rect(1142, 270, 244, 1, t["border"]),
        f'<circle cx="1159" cy="234" r="4" fill="{t["accent"]}"/>',
        _text(1175, 232, "本地音源", ink, weight=700), _text(1175, 250, "1 首匹配", muted, size=12),
        _text(1175, 300, "参考在线音源", ink, weight=700), _text(1175, 318, "尚未添加", muted, size=12),
        _text(1374, 310, "添加音源", accent, weight=680, anchor="end"),
        _transport(t),
    ]
    return out


def _roaming(t: dict[str, str]) -> list[str]:
    modes = (
        ("熟悉模式", "播放熟悉的歌曲", "heart"), ("新鲜模式", "发现较少播放的歌曲", "spark"), ("抖音漫游", "短视频热门风格", "music"),
        ("DJ 模式", "连续节拍与混音感", "headphones"), ("图书馆", "低干扰、适合阅读", "list"), ("Chill 放松", "慢节奏、松弛氛围", "roaming"),
        ("快乐时光", "明亮、轻快、适合日常", "sun"), ("小酒馆", "夜晚人声与微醺氛围", "music"), ("深夜 EMO", "深夜情绪向歌曲", "moon"),
        ("助眠模式", "舒缓、低刺激", "moon"), ("动感健身", "高能量、适合运动", "bolt"), ("洗澡", "轻松、随手播放", "music"),
        ("电音", "电子节拍与合成器", "bolt"), ("好运", "轻快、积极的歌曲", "spark"), ("粤语", "粤语歌曲", "music"),
        ("通勤必听", "适合通勤路上的歌曲", "roaming"), ("失恋必听", "失恋情绪向歌曲", "heart"), ("躺平", "慢节奏、低压力", "moon"),
        ("欧美", "欧美歌曲", "headphones"), ("打扫", "适合家务和整理", "sun"), ("国风", "国风与华语氛围", "music"),
    )
    out = _workspace(t, "漫游") + [_text(CONTENT_X, 134, "按场景选歌", t["textSecondary"])]
    for index, (title, description, symbol) in enumerate(modes):
        x, y = CONTENT_X + index % 3 * 387, 158 + index // 3 * 74
        out += [
            _rect(x, y, 378, 64, t["surface"], radius=12, border=t["accentText"] if index == 0 else t["border"]),
            _rect(x + 12, y + 14, 36, 36, t["elevatedSurface"], radius=10),
            _icon(symbol, x + 21, y + 23, t["accentText"]),
            _text(x + 58, y + 28, title, t["textPrimary"], weight=700),
            _text(x + 58, y + 47, description, t["textSecondary"], size=12),
        ]
    return out + [_transport(t)]


def _settings(t: dict[str, str], category: str) -> list[str]:
    x, y, panel_x = CONTENT_X, 128, 448
    ink, muted, accent = t["textPrimary"], t["textSecondary"], t["accentText"]
    out = _workspace(t, "设置") + [_rect(x, y, 180, 246, t["surface"], radius=16, border=t["border"])]
    for index, label in enumerate(("播放", "设备", "音源", "外观", "诊断")):
        top = y + 8 + index * 46
        if label == category:
            out += [_rect(x + 8, top, 164, 42, t["accent"], radius=10, opacity=0.1), _rect(x + 8, top + 10, 3, 22, t["accent"], radius=2)]
        out.append(_text(x + 20, top + 27, label, accent if label == category else muted, weight=680 if label == category else 500))
    if category == "外观":
        out += [_rect(panel_x, y, 956, 126, t["surface"], radius=16, border=t["border"]), _text(panel_x + 18, y + 35, "主题", ink, size=20, weight=700)]
        for index, label in enumerate(("跟随系统", "浅色", "深色", "高对比")):
            left = panel_x + 18 + index * 232
            bg = t["elevatedSurface"]
            is_active = index == (1 if t["background"] == TOKENS["themes"]["light"]["background"] else 2)
            out += [_rect(left, y + 50, 224, 58, bg, radius=10, border=accent if is_active else t["border"]), _text(left + 36, y + 86, label, accent if is_active else ink)]
            if is_active:
                out.append(_icon("check", left + 12, y + 73, accent))
        out += [_rect(panel_x, 268, 956, 224, t["surface"], radius=16, border=t["border"]), _text(panel_x + 18, 303, "颜色、文字与动效", ink, size=20, weight=700)]
        for index, (label, choice) in enumerate((("强调色", "青绿"), ("字体缩放", "100%"), ("减少动态效果", "跟随系统"))):
            top = 316 + index * 50
            if index:
                out.append(_rect(panel_x + 18, top, 920, 1, t["border"]))
            out += [_text(panel_x + 30, top + 29, label, ink, weight=620), _rect(1260, top + 9, 124, 34, t["elevatedSurface"], radius=8, border=t["border"]), _text(1272, top + 30, choice, ink, size=12), _icon("right", 1360, top + 18, muted, 14)]
    else:
        out += [_rect(panel_x, y, 956, 176, t["surface"], radius=16, border=t["border"]), _text(panel_x + 18, y + 35, "播放行为", ink, size=20, weight=700)]
        for index, label in enumerate(("启动时恢复上次队列", "来源失败时自动回退")):
            top = y + 48 + index * 56
            if index:
                out.append(_rect(panel_x + 18, top, 920, 1, t["border"]))
            out += [_text(panel_x + 30, top + 35, label, ink, weight=620), _rect(1355, top + 19, 20, 20, accent, radius=5), _icon("check", 1356, top + 20, t["onAccent"])]
    return out + [_transport(t)]


def _stage() -> list[str]:
    tokens = TOKENS["stage"]
    t = TOKENS["themes"]["dark"] | {
        "surface": tokens["transportSurface"][:7], "textPrimary": tokens["lyricsPrimary"],
    }
    ink, muted, accent = tokens["lyricsPrimary"], tokens["lyricsSecondary"], tokens["lyricsHighlight"]
    out = _canvas("ToneFerry 全屏播放", tokens["background"])
    out += [
        '<defs><radialGradient id="stage-halo" cx="25%" cy="42%" r="75%">'
        f'<stop stop-color="{t["elevatedSurface"]}"/><stop offset="1" stop-color="{tokens["background"]}"/></radialGradient></defs>',
        _rect(0, 0, WIDTH, PLAYER_TOP, "url(#stage-halo)"),
        _choice(t, 24, 9, 134, "返回工作区", symbol="left"),
        _text(1404, 33, "当前曲目", muted, size=12, anchor="end"),
        _art("city", 128, 166, 360, 360, 16),
        _text(128, 579, TRACKS[0][0], ink, size=28, weight=740),
        _text(128, 608, f"{TRACKS[0][1]} · 本地音源", muted),
        _icon("heart", 138, 634, ink), _choice(t, 171, 624, 96, "来源", symbol="device"), _icon("more", 282, 634, ink),
    ]
    lines = ("城市的灯火，落在晚风里", "你听见了吗，远处的回声", "把喜欢的声音带回桌面", "让每一次播放都有自己的方向", "再远的夜，也有一段旋律回应你")
    for index, line in enumerate(lines):
        active = index == 2
        y = 292 + index * 58
        if active:
            out.append(_rect(600, y - 33, 3, 45, accent, radius=2))
        out.append(_text(618 if active else 604, y, line, ink if active else muted, size=28 if active else 25, weight=760 if active else 630))
    return out + [_transport(t, stage=True, use_art=True)]


def _source_scenarios(t: dict[str, str]) -> list[str]:
    ink, muted, accent = t["textPrimary"], t["textSecondary"], t["accentText"]
    out = _canvas("ToneFerry 音源场景", t["background"]) + [
        _text(48, 66, "音源场景", ink, size=32, weight=740),
        _text(48, 100, "首页主操作与搜索反馈", muted, size=16),
    ]
    examples = (
        ("无可用音源", "启用本地音源", "本地音源已停用", "没有可搜索的音源", "提供「启用本地音源」与管理入口"),
        ("仅本地 · 初次使用", "播放样例", "可打开本地音频文件", "只展示本地匹配", "显示「添加音源」入口"),
        ("仅本地 · 恢复队列", "继续上次", "显示曲目、来源与进度", "和仅本地首次使用相同", "恢复后以暂停状态等待用户"),
        ("仅在线音源", "搜索歌曲", "提供管理音源入口", "只展示在线结果", "键入仅查本地记录，提交才查在线"),
        ("本地 + 在线", "继续上次", "本地文件入口仍可用", "找到 2 首，来自 2 个音源", "同一录音合并，显示「+1 个来源」"),
        ("在线失败 · 本地可用", "继续上次", "本地曲目可继续播放", "已找到 1 首，来自 1 个音源", "保留结果，只重试失败音源"),
        ("在线音源待登录", "登录到音源服务", "也可启用本地音源", "登录后可搜索在线歌曲", "授权完成后继续原查询"),
        ("在线不可用 · 无本地", "重试在线音源", "连接失败提示保留", "当前无法完成搜索", "重试后继续原查询"),
    )
    for index, (label, action, home, result, note) in enumerate(examples):
        x = 48 + index % 2 * 684
        y = 128 + index // 2 * 180
        center = x + 296
        out += [
            _rect(x, y, 660, 162, t["surface"], radius=16, border=t["border"]),
            _text(x + 22, y + 33, label, ink, size=20, weight=720),
            _rect(center - 18, y + 55, 1, 86, t["border"]),
            _text(x + 22, y + 65, "首页", muted, size=12),
            _text(center, y + 65, "搜索", muted, size=12),
            _choice(t, x + 22, y + 74, 140, action, primary=True),
            _text(x + 22, y + 138, home, muted),
            _text(center, y + 99, result, accent, size=16, weight=680),
            _text(center, y + 128, note, muted),
        ]
    return out


def _write(name: str, content: list[str]) -> None:
    DESIGN.joinpath("svg", f"toneferry-{name}.svg").write_text("\n".join(content + ["</svg>\n"]), encoding="utf-8")


if __name__ == "__main__":
    for theme in ("light", "dark"):
        t = TOKENS["themes"][theme]
        suffix = "-dark" if theme == "dark" else ""
        _write(f"shell{suffix}-v1", _home(t))
        _write(f"search{suffix}-v1", _search(t))
        _write(f"search-dropdown{suffix}-v1", _home(t, dropdown=True))
        _write(f"roaming{suffix}-v1", _roaming(t))
        _write(f"settings{suffix}-v1", _settings(t, "播放"))
        _write(f"appearance{suffix}-v1", _settings(t, "外观"))
        _write(f"source-states{suffix}-v1", _source_scenarios(t))
    _write("immersive-2d-v2", _stage())
