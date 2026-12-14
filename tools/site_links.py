"""Validate links against the ids Jekyll actually emitted, after staging."""
from html.parser import HTMLParser
from pathlib import Path
import sys
from urllib.parse import unquote, urljoin, urlsplit


class Page(HTMLParser):
    def __init__(self, path):
        super().__init__()
        self.ids = set()
        self.links = []
        self.feed(path.read_text(encoding="utf-8"))
        self.close()

    def handle_starttag(self, tag, attrs):
        for name, value in attrs:
            if name == "id" or (tag == "a" and name == "name"):
                self.ids.add(value)
            if name == "href" and value:
                self.links.append(value)


def check(root):
    pages = {p: Page(p) for p in root.rglob("*.html")}
    if not any(p.name == "SPEC.html" for p in pages):
        yield "missing rendered specification"
    for path, page in pages.items():
        for href in page.links:
            url = urlsplit(urljoin("/" + path.relative_to(root).as_posix(), href))
            if url.scheme or url.netloc:
                continue
            relative = unquote(url.path).lstrip("/").removeprefix("EigenScript/")
            target = root / relative
            if target.is_dir():
                target /= "index.html"
            if target.name != "SPEC.html":
                continue
            if not target.is_file() or (url.fragment and
                    unquote(url.fragment) not in pages[target].ids):
                yield f"{path}: unresolved {href}"


if __name__ == "__main__":
    errors = list(check(Path(sys.argv[1])))
    if errors:
        sys.exit("\n".join(errors))
