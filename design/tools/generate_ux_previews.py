from __future__ import annotations

from pathlib import Path


OUT = Path(__file__).resolve().parents[1] / "svg"


THEMES = {
    "light": {
        "bg": "#F6F8FC",
        "surface": "#FFFFFF",
        "surface2": "#F0F4FA",
        "border": "#E3EAF3",
        "text": "#10233D",
        "secondary": "#60738D",
        "muted": "#8A98AA",
        "accent": "#0F9F93",
        "accentSoft": "#E3F8F5",
        "blue": "#2563EB",
        "warning": "#C98A16",
        "error": "#E45F45",
        "player": "#FFFFFF",
        "hero": "#E7F4F7",
        "cover": "#D8EAFD",
    },
    "dark": {
        "bg": "#0E1524",
        "surface": "#162033",
        "surface2": "#1B273A",
        "border": "#27364B",
        "text": "#F2F6FC",
        "secondary": "#B5C2D4",
        "muted": "#8F9DB1",
        "accent": "#43D6C5",
        "accentSoft": "#1C3E43",
        "blue": "#5A9BFF",
        "warning": "#E5B74A",
        "error": "#FF9278",
        "player": "#162033",
        "hero": "#162D3C",
        "cover": "#253E68",
    },
}


def esc(value: str) -> str:
    return value.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def text(x: int, y: int, value: str, size: int = 14, fill: str = "{text}", weight: int = 400, anchor: str = "start") -> str:
    return f'<text x="{x}" y="{y}" font-family="Inter, Noto Sans SC, sans-serif" font-size="{size}" font-weight="{weight}" text-anchor="{anchor}" fill="{fill}">{esc(value)}</text>'


def rect(x: int, y: int, w: int, h: int, fill: str, rx: int = 0, stroke: str | None = None, sw: int = 1) -> str:
    stroke_attr = f' stroke="{stroke}" stroke-width="{sw}"' if stroke else ""
    return f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="{fill}"{stroke_attr}/>'


def logo(t: dict) -> str:
    return (
        rect(28, 19, 42, 42, t["text"], 13)
        + f'<path d="M38 40h3v10h-3zM44 34h3v22h-3zM50 30h3v30h-3zM56 34h3v22h-3zM62 40h3v10h-3z" fill="{t["accent"]}"/>'
        + f'<path d="M50 39l9 6-9 6z" fill="{t["error"]}"/>'
        + text(84, 47, "ToneFerry", 20, t["text"], 700)
        + text(84, 66, "音渡 · 你的桌面音乐空间", 11, t["muted"])
    )


def header(t: dict) -> str:
    return (
        rect(0, 0, 1440, 82, t["surface"])
        + f'<line x1="0" y1="82" x2="1440" y2="82" stroke="{t["border"]}"/>'
        + logo(t)
        + rect(500, 19, 440, 44, t["surface2"], 14, t["border"])
        + f'<circle cx="526" cy="40" r="8" fill="none" stroke="{t["secondary"]}" stroke-width="2"/><line x1="532" y1="46" x2="538" y2="52" stroke="{t["secondary"]}" stroke-width="2" stroke-linecap="round"/>'
        + text(552, 46, "搜索歌曲、歌手或专辑", 14, t["muted"])
        + rect(870, 30, 48, 22, t["surface"], 8, t["border"])
        + text(894, 45, "Ctrl K", 10, t["muted"], 600, "middle")
        + text(1160, 47, "全局任务", 12, t["secondary"], 600)
        + rect(1268, 29, 60, 24, t["surface2"], 8, t["border"])
        + text(1298, 45, "菜单", 11, t["secondary"], 600, "middle")
        + f'<circle cx="1352" cy="41" r="8" fill="{t["border"]}"/><circle cx="1378" cy="41" r="8" fill="{t["border"]}"/><circle cx="1404" cy="41" r="8" fill="{t["error"]}"/>'
    )


def nav(t: dict, selected: str) -> str:
    labels = [("首页", 160), ("搜索", 208), ("漫游", 256), ("队列", 304), ("收藏", 352), ("设置", 400)]
    out = rect(0, 82, 252, 730, t["surface"]) + f'<line x1="252" y1="82" x2="252" y2="812" stroke="{t["border"]}"/>'
    out += text(28, 124, "主导航", 11, t["muted"], 700)
    for label, y in labels:
        if label == selected:
            out += rect(16, y - 28, 220, 40, t["accentSoft"], 12) + rect(16, y - 28, 4, 40, t["accent"], 2)
        out += text(44, y - 2, label, 14, t["accent"] if label == selected else t["secondary"], 700 if label == selected else 400)
    out += text(28, 438, "当前音源", 11, t["muted"], 700)
    out += rect(16, 458, 220, 72, t["surface2"], 14)
    out += text(32, 486, "本地音源", 13, t["text"], 700) + text(32, 510, "已启用 · 可离线播放", 11, t["muted"])
    out += rect(16, 586, 220, 60, t["accentSoft"], 14)
    out += text(32, 614, "添加音源", 13, t["accent"], 700) + text(32, 634, "管理签名插件", 11, t["secondary"])
    return out


def icon(name: str, x: int, y: int, color: str, size: int = 18) -> str:
    s = size
    if name == "previous":
        return f'<g transform="translate({x} {y})" fill="none" stroke="{color}" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-label="上一首"><path d="M{int(s*.8)} 2L{int(s*.15)} {s/2}l{int(s*.65)} {int(s*.5)}z" fill="{color}" stroke="none"/><path d="M{int(s*.15)} 2v{int(s-4)}"/><path d="M{int(s*.95)} 2L{int(s*.3)} {s/2}l{int(s*.65)} {int(s*.5)}z" fill="{color}" stroke="none"/></g>'
    if name == "next":
        return f'<g transform="translate({x} {y})" fill="none" stroke="{color}" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-label="下一首"><path d="M{int(s*.2)} 2L{int(s*.85)} {s/2}l-{int(s*.65)} {int(s*.5)}z" fill="{color}" stroke="none"/><path d="M{int(s*.85)} 2v{int(s-4)}"/><path d="M{int(s*.05)} 2L{int(s*.7)} {s/2}l-{int(s*.65)} {int(s*.5)}z" fill="{color}" stroke="none"/></g>'
    if name == "play":
        return f'<path d="M{x+int(s*.28)} {y+int(s*.12)}L{x+int(s*.78)} {y+int(s*.5)}L{x+int(s*.28)} {y+int(s*.88)}Z" fill="{color}" aria-label="播放"/>'
    if name == "shuffle":
        return f'<g transform="translate({x} {y})" fill="none" stroke="{color}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-label="随机"><path d="M2 4h3c4 0 5 10 9 10h2"/><path d="M13 11l3 3-3 3"/><path d="M2 14h3c1.5 0 2.5-1 3.5-2.5"/><path d="M11.5 5.5C12.5 4.5 13 4 14 4h2"/><path d="M13 1l3 3-3 3"/></g>'
    if name == "repeat":
        return f'<g transform="translate({x} {y})" fill="none" stroke="{color}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-label="循环"><path d="M4 6h10l-2-2"/><path d="M14 6l-2 2"/><path d="M14 12H4l2 2"/><path d="M4 12l2-2"/></g>'
    if name == "volume":
        return f'<g transform="translate({x} {y})" fill="none" stroke="{color}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-label="音量"><path d="M2 8h3l4-4v12l-4-4H2z" fill="{color}" stroke="none"/><path d="M12 7c1.5 1.5 1.5 4.5 0 6"/><path d="M14.5 5c2.5 2.5 2.5 7.5 0 10"/></g>'
    if name == "device":
        return f'<g transform="translate({x} {y})" fill="none" stroke="{color}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-label="输出设备"><path d="M3 10l7-7 4 4-7 7H3z"/><path d="M10 14l3 3"/><path d="M5 8l2 2"/></g>'
    if name == "queue":
        return f'<g transform="translate({x} {y})" fill="none" stroke="{color}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-label="队列"><path d="M3 4h10M3 9h10M3 14h6"/><path d="M15 12v5M12.5 14.5h5"/></g>'
    return ""


def player(t: dict) -> str:
    out = rect(0, 812, 1440, 88, t["player"]) + f'<line x1="0" y1="812" x2="1440" y2="812" stroke="{t["border"]}"/>'
    out += rect(30, 824, 56, 56, t["cover"], 12)
    out += text(58, 859, "♫", 25, t["secondary"], 400, "middle")
    out += text(102, 844, "晚风里的城市", 13, t["text"], 700) + text(102, 866, "本地音源", 11, t["muted"])

    out += icon("shuffle", 638, 833, t["text"], 18)
    out += icon("previous", 686, 834, t["text"], 18)
    out += rect(732, 822, 52, 52, t["accentSoft"], 26)
    out += icon("play", 750, 838, t["accent"], 18)
    out += icon("next", 802, 834, t["text"], 18)
    out += icon("repeat", 850, 833, t["text"], 18)

    out += text(406, 877, "01:35", 10, t["muted"], 400, "end")
    out += rect(422, 870, 658, 6, t["border"], 3) + rect(422, 870, 248, 6, t["accent"], 3)
    out += '<circle cx="670" cy="873" r="8" fill="{surface}" stroke="{accent}" stroke-width="2"/>'.format(surface=t["surface"], accent=t["accent"])
    out += text(1094, 877, "04:12", 10, t["muted"])

    out += icon("volume", 1216, 835, t["text"], 18)
    out += rect(1248, 842, 104, 6, t["border"], 3) + rect(1248, 842, 76, 6, t["accent"], 3)
    out += '<circle cx="1324" cy="845" r="8" fill="{surface}" stroke="{accent}" stroke-width="2"/>'.format(surface=t["surface"], accent=t["accent"])
    out += icon("device", 1366, 834, t["text"], 18) + icon("queue", 1404, 834, t["text"], 18)
    return out


def shell(theme: str) -> str:
    t = THEMES[theme]
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="1440" height="900" viewBox="0 0 1440 900"><title>ToneFerry 首页 UX 稿</title>', rect(0, 0, 1440, 900, t["bg"]), header(t), nav(t, "首页")]
    out.append(rect(276, 116, 1134, 224, t["hero"], 24))
    out += [text(308, 160, "今天想听什么", 13, t["accent"], 700), text(308, 204, "把喜欢的声音，带回桌面", 30, t["text"], 700), text(308, 232, "离线播放本地文件，连接已启用音源，继续你的播放。", 14, t["secondary"]), rect(308, 262, 136, 42, t["text"], 12), text(376, 288, "播放样例", 13, t["surface"], 700, "middle"), rect(456, 262, 136, 42, t["surface"], 12, t["border"]), text(524, 288, "打开文件", 13, t["text"], 700, "middle"), rect(604, 262, 136, 42, t["accentSoft"], 12), text(672, 288, "漫游模式", 13, t["accent"], 700, "middle"), text(1268, 150, "离线可用", 11, t["accent"], 700)]
    out += [text(276, 396, "最近播放", 22, t["text"], 700), text(276, 422, "继续播放你刚刚听过的内容", 13, t["muted"]), text(1342, 402, "查看队列", 13, t["accent"], 700, "end")]
    cards = [(276, "晚风里的城市", "刚刚播放", t["cover"]), (546, "晨光漫游", "本地文件", t["surface2"]), (816, "专注工作流", "已收藏", t["accentSoft"]), (1086, "打开更多音乐", "搜索或导入", t["surface2"])]
    for x, title, sub, fill in cards:
        out.append(rect(x, 454, 248, 170, t["surface"], 18))
        out.append(rect(x + 18, 474, 64, 64, fill, 14))
        out.append(text(x + 100, 500, title, 14, t["text"], 700))
        out.append(text(x + 100, 524, sub, 12, t["muted"]))
        out.append(text(x + 100, 558, "播放", 12, t["accent"], 700))
    out += [text(276, 684, "音源状态", 16, t["text"], 700), rect(276, 700, 1134, 46, t["surface"], 12), text(298, 729, "本地音源", 13, t["text"], 700), text(520, 729, "已启用 · 签名校验通过", 12, t["accent"], 600), text(1342, 729, "设置音源", 12, t["accent"], 700, "end"), player(t), '</svg>']
    return "".join(out)


def search(theme: str) -> str:
    t = THEMES[theme]
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="1440" height="900" viewBox="0 0 1440 900"><title>ToneFerry 搜索 UX 稿</title>', rect(0, 0, 1440, 900, t["bg"]), header(t), nav(t, "搜索")]
    out += [text(276, 132, "搜索 / 周杰伦", 12, t["muted"]), text(276, 181, "搜索结果", 28, t["text"], 700), text(276, 210, "已找到 3 首歌曲，来自 2 个音源", 14, t["secondary"]), rect(276, 240, 700, 54, t["surface"], 14, t["accent"]), text(304, 274, "周杰伦", 15, t["text"], 700)]
    out += [text(276, 338, "歌曲", 18, t["text"], 700), text(460, 338, "艺人", 13, t["muted"], 600), text(650, 338, "专辑", 13, t["muted"], 600), text(862, 338, "来源", 13, t["muted"], 600)]
    rows = [("晴天", "周杰伦", "叶惠美", "本地音源"), ("稻香", "周杰伦", "魔杰座", "参考音源 A"), ("告白气球", "周杰伦", "周杰伦的床边故事", "参考音源 B")]
    for i, row in enumerate(rows):
        y = 362 + i * 66
        if i == 0:
            out.append(rect(276, y - 26, 700, 52, t["accentSoft"], 12))
        out += [text(292, y + 5, str(i + 1).zfill(2), 11, t["muted"]), text(340, y + 5, row[0], 14, t["text"], 700), text(460, y + 5, row[1], 13, t["secondary"]), text(650, y + 5, row[2], 13, t["secondary"]), text(862, y + 5, row[3], 12, t["accent"] if i == 0 else t["muted"]), text(944, y + 5, "更多", 12, t["secondary"], 600)]
    out += [rect(1012, 116, 398, 518, t["surface"], 20), text(1046, 158, "来源状态", 20, t["text"], 700), text(1046, 184, "结果会随音源状态实时更新", 12, t["muted"])]
    providers = [("本地音源", "可用 · 1 首匹配", t["accent"]), ("参考音源 A", "部分可用 · 2 首匹配", t["warning"]), ("参考音源 B", "需要登录", t["error"])]
    for i, (name, status, color) in enumerate(providers):
        y = 226 + i * 92
        out += [rect(1046, y, 330, 68, t["surface2"], 14), text(1070, y + 28, name, 13, t["text"], 700), text(1070, y + 50, status, 11, t["muted"]), text(1348, y + 36, "可用" if i == 0 else ("重试" if i == 1 else "登录"), 12, color, 700, "end")]
    out += [text(1046, 526, "搜索只返回歌曲结果", 13, t["text"], 700), text(1046, 552, "歌手、专辑和歌单分类属于后续范围。", 12, t["muted"]), rect(1046, 578, 130, 36, t["accentSoft"], 10), text(1111, 601, "管理音源", 12, t["accent"], 700, "middle"), player(t), '</svg>']
    return "".join(out)


def roaming(theme: str) -> str:
    t = THEMES[theme]
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="1440" height="900" viewBox="0 0 1440 900"><title>ToneFerry 漫游模式 UX 稿</title>', rect(0, 0, 1440, 900, t["bg"]), header(t), nav(t, "漫游")]
    out += [text(276, 132, "漫游模式", 12, t["muted"]), text(276, 181, "听歌模式", 30, t["text"], 500), text(276, 210, "按场景选歌", 16, t["secondary"]), text(276, 258, "常用模式", 22, t["text"], 500)]
    modes = [
        ("熟悉模式", "♡"), ("新鲜模式", "✦"), ("抖音漫游", "♫"),
        ("DJ模式", "◉"), ("图书馆", "▣"), ("Chill 放松", "◒"),
        ("快乐时光", "☻"), ("小酒馆", "⚱"), ("深夜 EMO", "☹"),
        ("助眠模式", "☾"), ("动感健身", "⚡"), ("洗澡", "⌁"),
        ("电音", "▦"), ("好运", "✧"), ("粤语", "劲"),
        ("通勤必听", "▣"), ("失恋必听", "♥"), ("躺平", "♨"),
        ("欧美", "En"), ("打扫", "✣"), ("国风", "⌁"),
    ]
    card_w, card_h = 348, 60
    for i, (name, glyph) in enumerate(modes):
        col, row = i % 3, i // 3
        x, y = 276 + col * 372, 286 + row * 70
        selected = name == "粤语"
        out.append(rect(x, y, card_w, card_h, t["surface"], 15, t["error"] if selected else t["border"], 2 if selected else 1))
        out.append(text(x + 30, y + 39, glyph, 22, t["text"], 700, "middle"))
        out.append(text(x + 56, y + 39, name, 16, t["text"], 500))
    out += [text(276, 786, "点击任一模式后，直接进入歌曲播放页并将同类型歌曲加入当前播放队列。", 12, t["muted"]), player(t), '</svg>']
    return "".join(out)


def search_dropdown(theme: str) -> str:
    t = THEMES[theme]
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="1440" height="900" viewBox="0 0 1440 900"><title>ToneFerry 搜索下拉 UX 稿</title>', rect(0, 0, 1440, 900, t["bg"]), header(t), nav(t, "首页")]
    out += [rect(500, 19, 440, 44, t["surface"], 14, t["accent"]), text(552, 46, "周杰伦", 14, t["text"], 700), rect(500, 68, 440, 216, t["surface"], 14, t["border"]), text(528, 102, "最近搜索", 12, t["muted"], 700), text(528, 136, "周杰伦", 13, t["text"], 600), text(528, 168, "告白气球", 13, t["secondary"]), text(528, 200, "我的收藏", 12, t["muted"], 700), text(528, 234, "晴天", 13, t["text"], 600), text(528, 266, "稻香", 13, t["secondary"]), text(944, 102, "Enter 搜索", 11, t["muted"], 600, "end"), text(276, 140, "搜索下拉", 24, t["text"], 700), text(276, 176, "输入为空显示最近搜索，有输入时显示本地匹配。", 13, t["secondary"]), rect(276, 220, 760, 180, t["surface"], 16), text(306, 260, "本地匹配", 16, t["text"], 700), text(306, 302, "晴天", 14, t["text"], 700), text(520, 302, "周杰伦 · 收藏", 12, t["muted"]), text(306, 344, "稻香", 14, t["text"], 700), text(520, 344, "周杰伦 · 播放历史", 12, t["muted"]), text(306, 386, "按 Enter 提交完整搜索", 12, t["accent"], 600), player(t), '</svg>']
    return "".join(out)


def settings(theme: str, category: str) -> str:
    t = THEMES[theme]
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="1440" height="900" viewBox="0 0 1440 900"><title>ToneFerry 统一设置 UX 稿</title>', rect(0, 0, 1440, 900, t["bg"]), header(t), nav(t, "设置")]
    out += [text(276, 132, f"设置 / {category}", 12, t["muted"]), text(276, 181, "设置", 28, t["text"], 700), text(276, 210, "所有偏好集中在一个页面中，切换分类不会离开设置。", 14, t["secondary"]), rect(276, 244, 220, 470, t["surface"], 18), text(302, 284, "设置分类", 13, t["text"], 700)]
    cats = ["通用", "播放", "设备", "网络", "音源", "账号", "外观", "诊断"]
    for i, name in enumerate(cats):
        y = 326 + i * 42
        if name == category:
            out.append(rect(294, y - 22, 184, 36, t["accentSoft"], 10))
        out.append(text(316, y, name, 13, t["accent"] if name == category else t["secondary"], 700 if name == category else 400))
    if category == "外观":
        out += [rect(536, 244, 874, 202, t["surface"], 18), text(566, 284, "主题", 16, t["text"], 700), text(566, 314, "跟随系统、浅色、深色或高对比", 12, t["muted"]), rect(566, 338, 170, 64, t["surface2"], 12), text(651, 376, "跟随系统", 13, t["text"], 700, "middle"), rect(756, 338, 170, 64, t["accentSoft"], 12), text(841, 376, "浅色", 13, t["accent"], 700, "middle"), rect(946, 338, 170, 64, t["surface2"], 12), text(1031, 376, "深色", 13, t["secondary"], 700, "middle"), rect(1136, 338, 170, 64, t["surface2"], 12), text(1221, 376, "高对比", 13, t["secondary"], 700, "middle"), rect(536, 470, 424, 244, t["surface"], 18), text(566, 510, "强调色与文字", 16, t["text"], 700), text(566, 540, "预设颜色会自动生成可读文字颜色", 12, t["muted"]), text(566, 584, "青绿", 13, t["accent"], 700), text(680, 584, "蓝色", 13, t["blue"], 700), text(794, 584, "珊瑚", 13, t["error"], 700), text(566, 638, "字体缩放", 13, t["text"], 700), text(854, 638, "100%", 12, t["secondary"], 600, "end"), rect(566, 654, 310, 6, t["border"], 3), rect(566, 654, 110, 6, t["accent"], 3), text(566, 692, "减少动态效果", 13, t["text"], 700), text(854, 692, "跟随系统", 12, t["secondary"], 600, "end"), rect(990, 470, 420, 244, t["surface"], 18), text(1020, 510, "保存状态", 16, t["text"], 700), text(1020, 548, "已保存", 13, t["accent"], 700), text(1020, 580, "修改后立即保存。失败时恢复原值。", 12, t["muted"])]
    else:
        out += [rect(536, 244, 404, 202, t["surface"], 18), rect(960, 244, 450, 202, t["surface"], 18), rect(536, 470, 404, 244, t["surface"], 18), rect(960, 470, 450, 244, t["surface"], 18)]
        out += [text(566, 284, "播放行为", 16, t["text"], 700), text(566, 324, "启动时恢复上次队列", 13, t["text"]), text(870, 324, "开启", 12, t["accent"], 700, "end"), text(566, 374, "自动回退", 13, t["text"]), text(870, 374, "开启", 12, t["accent"], 700, "end"), text(990, 284, "输出设备", 16, t["text"], 700), text(990, 322, "当前实际设备", 12, t["muted"]), rect(990, 338, 382, 48, t["surface2"], 12, t["border"]), text(1012, 368, "系统默认输出", 13, t["text"], 700), text(566, 510, "网络与缓存", 16, t["text"], 700), text(566, 548, "跟随系统代理", 13, t["text"]), text(566, 600, "缓存用量", 13, t["text"]), text(870, 600, "1.2 GB", 13, t["accent"], 700, "end"), text(990, 510, "诊断与维护", 16, t["text"], 700), text(990, 548, "插件健康", 13, t["text"]), text(1372, 548, "查看", 12, t["accent"], 700, "end"), text(990, 600, "数据库检查与恢复", 13, t["text"]), text(1372, 600, "打开", 12, t["accent"], 700, "end"), text(990, 652, "导出脱敏诊断包", 13, t["text"]), text(1372, 652, "导出", 12, t["accent"], 700, "end")]
    out += [player(t), '</svg>']
    return "".join(out)


def write(name: str, content: str) -> None:
    OUT.joinpath(name).write_text(content, encoding="utf-8")


for theme in THEMES:
    suffix = "-dark" if theme == "dark" else ""
    write(f"toneferry-shell{suffix}-v1.svg", shell(theme))
    write(f"toneferry-search{suffix}-v1.svg", search(theme))
    write(f"toneferry-roaming{suffix}-v1.svg", roaming(theme))
    write(f"toneferry-search-dropdown{suffix}-v1.svg", search_dropdown(theme))
    write(f"toneferry-settings{suffix}-v1.svg", settings(theme, "播放"))
    write(f"toneferry-appearance{suffix}-v1.svg", settings(theme, "外观"))
