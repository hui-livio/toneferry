"""Read actual file and stream metadata for the local ToneFerry sample catalog."""

import csv
from html import escape
import json
from pathlib import Path
import subprocess
import sys
from urllib.parse import quote

COLUMNS = ["歌曲名 / 文件名", "场景", "格式", "编码", "声道", "封面", "歌词", "歌手", "专辑",
           "时长估值(s)", "采样率(Hz)", "位深", "标题标签", "音频路径", "歌词路径", "封面路径"]
PROFILES = {"full": "完整", "lrc-only": "仅外置歌词", "embedded-only": "仅内嵌歌词",
            "cover-only": "仅封面", "bare": "无图无词", "mono": "单声道", "surround": "环绕声"}


def source(embedded, external):
    if embedded and external:
        return "内嵌和外置"
    return "内嵌" if embedded else "外置" if external else "无"


def describe(path, root):
    probe = subprocess.check_output([
        "ffprobe", "-v", "error", "-show_streams", "-show_format", "-of", "json", path
    ])
    data = json.loads(probe)
    audio, = [s for s in data["streams"] if s["codec_type"] == "audio"]
    fmt = data["format"]
    tags = {key.lower(): value.strip() for obj in (fmt, audio)
            for key, value in obj.get("tags", {}).items() if value.strip()}
    embedded = any(s["disposition"]["attached_pic"] for s in data["streams"])
    words = any(k.startswith(("lyrics", "unsyncedlyrics")) for k in tags)
    lrc = path.with_suffix(".lrc")
    png = path.with_suffix(".png")
    layout = audio.get("channel_layout") or {1: "mono", 2: "stereo"}.get(audio["channels"], "")
    name = tags.get("title", path.stem)
    if path.stem == "star-spangled-banner":
        name = tags.get("title", "The Star-Spangled Banner")
    scenario = PROFILES.get(path.parent.name, "基础样本")
    if path.parent.name == "cellar":
        scenario = "CELLAR " + path.name[:2]
    if path.parent.name == "probes":
        scenario = "静音探测"
    bits = audio.get("bits_per_raw_sample") or audio.get("bits_per_sample") or ""
    return [name, scenario, path.suffix[1:].upper(), audio["codec_name"],
            f'{audio["channels"]} {layout}', source(embedded, png.is_file()),
            source(words, lrc.is_file()), tags.get("artist", ""), tags.get("album", ""),
            fmt.get("duration", ""), audio["sample_rate"], bits, "有" if "title" in tags else "无",
            str(path.relative_to(root)), str(lrc.relative_to(root)) if lrc.is_file() else "",
            str(png.relative_to(root)) if png.is_file() else ""]


def render(root, rows):
    meta = root / "metadata"
    with (meta / "songs.tsv").open("w", encoding="utf-8-sig", newline="") as out:
        writer = csv.writer(out, delimiter="\t", lineterminator="\n")
        writer.writerow(COLUMNS)
        writer.writerows(rows)
    with (meta / "songs.html").open("w", encoding="utf-8") as out:
        out.write("""<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<title>ToneFerry · 本地测试音源</title>
<style>
body{margin:2vw;font:15px system-ui;color:#14363b;background:#f3f7f6}
h1{font-size:24px}input,select{padding:8px;border:1px solid #93b6b3;border-radius:6px;margin:4px}
section{overflow:auto;max-height:72vh;margin-top:14px;background:white}
table{border-spacing:0;white-space:nowrap;font-size:14px}td,th{padding:10px;border-bottom:1px solid #dee8e6;text-align:left}
th{position:sticky;top:0;background:#185450;color:white;z-index:1}
td:first-child,th:first-child{position:sticky;left:0;max-width:270px;white-space:normal}
td:first-child{background:#edf5f4}th:first-child{z-index:2}tr:hover td{background:#fff4dc}
a{color:#126c75}
</style><h1>ToneFerry · 本地测试音源</h1>
<p>每行一个音频文件。路径相对数据集根目录。仅内嵌的歌词或封面保存在音频内，没有独立路径。</p>
<label>搜索 <input type="search" placeholder="曲名、歌手、路径"></label>
""")
        for i in (1, 2, 3, 4, 5, 6):
            out.write(f'<label>{COLUMNS[i]}<select data-index="{i}"><option value="">全部</option>')
            for value in sorted({row[i] for row in rows}):
                out.write(f"<option>{escape(value)}</option>")
            out.write("</select></label>")
        out.write('<output></output><section><table><thead><tr>')
        for key in COLUMNS:
            out.write(f"<th>{key}</th>")
        out.write("</tr></thead><tbody>")
        for row in rows:
            out.write("<tr>")
            for i, item in enumerate(row):
                text = escape(str(item)) if item else "—"
                if i >= 13 and item:
                    text = f'<a href="../{quote(item)}">{text}</a>'
                out.write(f"<td>{text}</td>")
            out.write("</tr>")
        out.write("""</tbody></table></section><script>
const rows = [...document.querySelectorAll('tbody tr')];
const filters = [...document.querySelectorAll('select')];
function update() {
  const q = document.querySelector('input').value.trim().toLowerCase();
  let count = 0;
  for (const row of rows) {
    row.hidden = !row.textContent.toLowerCase().includes(q) ||
      filters.some(f => f.value && row.cells[f.dataset.index].textContent !== f.value);
    if (!row.hidden) count++;
  }
  document.querySelector('output').textContent = count + ' / ' + rows.length + ' 个文件';
}
document.addEventListener('input', update);
update();
</script></html>""")


EXTENSIONS = {".flac", ".mp3", ".aac", ".m4a", ".wav", ".ogg", ".opus",
              ".aiff", ".wv", ".wma", ".ape", ".dsf", ".dff"}


def catalog(root):
    rows = []
    rejected = []
    with (root / "metadata/audio-report.tsv").open("w", newline="") as out:
        report = csv.writer(out, delimiter="\t", lineterminator="\n")
        report.writerow(["FILE", "CODEC", "SAMPLE_RATE", "CHANNELS", "DURATION_SECONDS",
                         "SIZE_BYTES", "BITS_PER_RAW_SAMPLE"])
        for folder in ("audio", "scenarios", "probes"):
            for path in sorted((root / folder).rglob("*")):
                if not path.is_file() or path.suffix.lower() not in EXTENSIONS:
                    continue
                try:
                    row = describe(path, root)
                except (subprocess.CalledProcessError, ValueError, KeyError, OSError) as error:
                    rejected.append(f"UNRECOGNIZED: {path.relative_to(root)} ({error})")
                    continue
                rows.append(row)
                if folder == "audio":
                    report.writerow([row[13], row[3], row[10], row[4].split()[0], row[9],
                                     path.stat().st_size, row[11]])
    render(root, rows)
    return rejected


if __name__ == "__main__":
    root = Path(sys.argv[1])
    errors = catalog(root)
    if errors:
        with (root / "logs/download.log").open("a") as log:
            for error in errors:
                print(error, file=sys.stderr)
                print(error, file=log)
        sys.exit(1)
