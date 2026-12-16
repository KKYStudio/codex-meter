"""Build the English panel from static labels only, before any session data loads."""
import json
import re
from pathlib import Path

translations = json.loads(Path("English.json").read_text(encoding="utf-8"))
source = Path("index.html").read_text(encoding="utf-8")


def translate(match):
    label = match.group().strip()
    return match.group().replace(label, translations[label])


# Labels are bounded by markup, JS quotes, escapes or line breaks.
html = re.sub(r"""[^'"<>\n\\]*[一-鿿][^'"<>\n\\]*""", translate, source)
html = html.replace('lang="zh-CN"', 'lang="en"').replace("～", "–").replace("。", ". ")
Path("build/index.en.html").write_text(html, encoding="utf-8")
