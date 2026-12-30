"""Small, lossless-in-order reader for the subset of GON used by progression tables.

Keep objects as alternating tokens, including duplicate script commands. Only
convert named tables or validated rules to dicts. Never interpret game scripts.
"""
import re


class FormatError(ValueError):
    pass


TOKEN = re.compile(r'\s+|,+|//[^\r\n]*|/\*.*?\*/|"(?:[^"\\]|\\.)*"|[{}\[\]]|[^\s,\[\]{}"/]+', re.S)


def parse(text):
    if len(text) > 2_000_000:
        raise FormatError('table_size')
    stack = [('root', [])]
    pos = 0
    while pos < len(text):
        match = TOKEN.match(text, pos)
        if match is None:
            raise FormatError('unsupported_token')
        token = match[0]
        pos = match.end()
        if token[0].isspace() or token[0] in ',/':
            continue
        if token in ('{', '['):
            if len(stack) >= 64:
                raise FormatError('table_depth')
            stack.append((token, []))
        elif token in ('}', ']'):
            opening, values = stack.pop()
            if (opening, token) not in (('{', '}'), ('[', ']')):
                raise FormatError('unexpected_close')
            stack[-1][1].append(tuple(values) if opening == '{' else values)
        else:
            # Preserve escapes verbatim. Data identifiers are checked separately.
            stack[-1][1].append(token[1:-1] if token.startswith('"') else token)
    if len(stack) != 1:
        raise FormatError('unclosed_table')
    return tuple(stack[0][1])


def pairs(node):
    if type(node) is not tuple or len(node) % 2 or not all(type(k) is str for k in node[::2]):
        raise FormatError('invalid_fields')
    return zip(node[::2], node[1::2], strict=True)


def fields(node):
    values = dict(pairs(node))
    if len(values)*2 != len(node):
        raise FormatError('duplicate_key')
    return values
