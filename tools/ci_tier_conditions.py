"""Read GitHub Actions job and step conditions for the CI tier checks."""

import re


TEMPLATE_TOKENS = re.compile(r"'|\$\{\{|\}\}")


def condition_expression(value):
    """Return a bare or single templated expression, or None for an invalid template."""
    raw = str(value)
    if "${{" not in raw:
        return raw.strip()
    if raw.startswith("${{"):
        # A delimiter in a single-quoted string is data. A doubled quote
        # toggles twice, leaving the scanner inside the same string.
        quoted = False
        for token in TEMPLATE_TOKENS.finditer(raw, 3):
            if token[0] == "'":
                quoted = not quoted
            elif not quoted:
                if token[0] == "}}" and token.end() == len(raw):
                    return raw[3:token.start()].strip() or None
                break
    return None
