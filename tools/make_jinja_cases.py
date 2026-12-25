#!/usr/bin/env python3
"""Write tests/jinja_cases.json: templates with what the real Jinja2 makes of them. Needs the jinja2 package; the test itself does not."""
import json, pathlib
from jinja2.sandbox import SandboxedEnvironment

CONTEXT = {
    'name': 'sw-1', 'n': 7, 'f': 2.5, 'big': 12345678901234567890, 'neg': -3, 'yes': True, 'no': False, 'none': None, 'empty': '', 'html': '<b>"x" & \'y\'</b>', 'uni': 'Zürich ß Ωmega',
    'items': [3, 1, 2], 'words': ['beta', 'Alpha', 'gamma', 'alpha'], 'nested': [[1, 2], [3, [4, 5]]], 'text': 'The quick  brown fox\njumps over\n\nthe lazy dog', 'mixed': [1, 'a', None, True, 2.0, {'k': [1]}],
    'd': {'b': 2, 'a': 1, 'c': {'x': [10, 20]}}, 'vlans': [{'vid': 10, 'name': 'users', 'site': 'A'}, {'vid': 20, 'name': 'voice', 'site': 'B'}, {'vid': 30, 'name': 'mgmt', 'site': 'A'}],
    'interfaces': [{'name': 'Gi0/1', 'enabled': True, 'mtu': 1500, 'ips': ['10.0.0.1/24', '10.0.1.1/24'], 'desc': 'uplink'}, {'name': 'Gi0/2', 'enabled': False, 'mtu': None, 'ips': [], 'desc': ''}],
}
EXPR = r'''
n + 2 * 3 - 1|n / 2|n // 2|n % 4|-n // 2|-n % 4|2 ** 10|2 ** -1|big * 10|big * big|f + n|f * 2|1.0|1e3|1e20|0.1 + 0.2|3.0 * 2|10 / 5|1_000|n == 7.0|1 < n < 10|1 < n > 10|not yes|yes and none|no or 'x'|n is odd|n is divisibleby 7
'a' ~ n ~ none ~ yes|'a' + 'b'|'ab' * 3|[1] + [2]|(1, 2)|(1,)|()|[]|{}|{'a': 1, 2: [3]}|'x' if no|'x' if no else 'y'|'q' in 'quiz'|3 in items|9 not in items|'a' in d|items[0]|items[-1]|items[1:]|items[::-1]|name[2:]|name[-1]|name[::2]|items[9]|d.a|d['c'].x[1]|d.zzz|d.zzz is defined|nothing is undefined|none is none
d.items()|d.keys()|d.values()|d.get('zz', 5)|d.get('zz')|d.items|name.upper()|name.replace('-', '_')|name.split('-')|' a b '.strip()|' a b '.split()|'a,b,,c'.split(',')|'a,b,c'.split(',', 1)|'a,b,c'.rsplit(',', 1)|name.startswith('sw')|name.endswith(('1', '2'))|name.find('-')|name.index('w')|name.title()|'x'.join(words)|'{:>5}|{:<4}|{:^5}'.format(n, 'a', 'b')|'{0} {1} {0}'.format(1, 2)|'{a:05.1f}'.format(a=f)|'%s-%03d-%.2f' % (name, n, f)|'%x %X %o %e' % (255, 255, 8, 1234.5)|'%5s|%-5s|' % ('a', 'b')|'%%' % ()|'{:,}'.format(1234567)|'{:x} {:#x} {:b}'.format(255, 255, 5)|'{!r}'.format('a')|name.count('s')|name.isdigit()|'12'.isdigit()|'12'.zfill(5)|'a'.center(5)|'a'.ljust(3) ~ '|'|'Hello'.swapcase()|'a-b-c'.partition('-')|'a-b-c'.rpartition('-')|text.splitlines()|name.encode('utf-8')|(5).bit_length()|items.index(2)|items.count(1)|'aXbX'.casefold()|uni.upper()|uni.lower()
'''
FILTER = r'''
-5|abs;;d|attr('a');;vlans|batch(2)|list;;items|batch(2, 'x')|list;;'hello world'|capitalize;;'a'|center(9);;nothing|default('x');;''|default('x');;''|default('x', true);;d|dictsort;;d|dictsort(true, 'value', true);;html|escape;;html|e|e;;html|forceescape;;1536|filesizeformat;;15360000|filesizeformat(true);;0|filesizeformat;;1|filesizeformat;;items|first;;''|first;;'3.7'|float;;'x'|float(1.5);;'%s %s'|format(1, 'b');;vlans|groupby('site')|list;;vlans|groupby('site')|map(attribute='grouper')|list;;'a\nb\n\nc'|indent;;'a\nb\n\nc'|indent(2, true, true);;'a\nb'|indent('> ');;'0x1f'|int(0, 16);;'12.7'|int;;'z'|int;;'z'|int(5);;3.99|int;;d|items|list;;words|join(', ');;vlans|join('|', attribute='name');;items|last;;words|length;;name|list;;'ABC'|lower;;vlans|map(attribute='vid')|join(',');;vlans|map(attribute='zz', default='-')|join(',');;words|map('upper')|list;;words|map('replace', 'a', 'o')|list;;items|max;;words|min;;vlans|max(attribute='vid');;[]|max;;d|pprint;;mixed|pprint;;words|reject('equalto', 'beta')|list;;vlans|rejectattr('site', 'equalto', 'A')|list;;'aaa'|replace('a', 'b', 2);;items|reverse|list;;'abc'|reverse;;2.567|round;;2.567|round(2);;2.5|round;;3.5|round;;2.1|round(0, 'ceil');;2.9|round(0, 'floor');;42|round;;html|safe;;items|select('odd')|list;;mixed|select|list;;interfaces|selectattr('enabled')|map(attribute='name')|list;;vlans|selectattr('vid', 'gt', 10)|map(attribute='name')|join(' ');;vlans|selectattr('vid', 'in', [10, 30])|list|length;;range(10)|slice(3)|list;;range(10)|slice(3, 'x')|list;;words|sort;;words|sort(true);;words|sort(case_sensitive=true);;vlans|sort(attribute='name')|map(attribute='vid')|list;;vlans|sort(attribute='site,vid', reverse=true)|map(attribute='vid')|list;;5|string|length;;'<p>a  <b>b</b></p>'|striptags;;items|sum;;vlans|sum(attribute='vid');;vlans|sum(attribute='vid', start=5);;'the bIg don\'t foo-bar'|title;;d|tojson;;html|tojson;;mixed|tojson;;d|tojson(indent=2);;'  x '|trim;;'xxaxx'|trim('x');;text|truncate(20);;text|truncate(20, true);;text|truncate(20, true, '..', 0);;'foo bar baz qux'|truncate(11);;words|unique|list;;words|unique(true)|list;;name|upper;;'a b/ü?'|urlencode;;{'a': 1, 'b': 'x y'}|urlencode;;'see http://example.com/x and www.foo.org'|urlize;;'see http://example.com/abcdefghijk'|urlize(12);;text|wordcount;;'aaa bbb ccc ddd'|wordwrap(7);;'aaaaaaaaaaaa b'|wordwrap(5);;{'class': 'x', 'id': none, 'b': 'c d'}|xmlattr;;items|zz;;1 is zz;;5 is number;;'a' is string;;d is mapping;;items is sequence;;items is iterable;;'ab' is lower;;'AB' is upper;;5 is eq(5);;5 is ge 4;;5 is sameas 5;;'x' is filter;;'upper' is filter;;'odd' is test;;name is callable;;2.0 is float;;2 is integer;;yes is boolean;;yes is true;;html is escaped;;items is in [[3, 1, 2]];;d|length;;d|list;;none|length;;n|length;;nothing|length;;nothing|join(',');;nothing + 1;;nothing.x;;d.zz.y;;1 / 0;;'a' + 1;;1 + 'a';;items[ 'a' ];;[3, 'a']|sort;;{}|first;;range(3);;range(1, 10, 3)|list;;range(100001)|length;;dict(a=1, b=2);;cycler('a', 'b').next();;lipsum is defined;;''.__class__;;name.__class__.__mro__;;d.__class__;;[].append(1);;items.append(4);;items.pop();;'{0.__class__}'.format(name);;namespace(a=1).a
'''
WHOLE = [
    '{% for i in items %}{{ loop.index }}/{{ loop.length }}:{{ i }}{% if not loop.last %}, {% endif %}{% endfor %}', '{% for i in [] %}x{% else %}none{% endfor %}', '{% for k, v in d.items() %}{{ k }}={{ v }};{% endfor %}',
    '{% for i in range(6) if i is even %}{{ loop.index0 }}-{{ i }} {% endfor %}', '{% for i in range(9) %}{% if i == 2 %}{% continue %}{% endif %}{{ i }}{% endfor %}',
    '{% for i in items %}{{ loop.previtem }}|{{ loop.nextitem }}|{{ loop.first }}|{{ loop.revindex }}|{{ loop.cycle("a","b") }}|{{ loop.changed(i > 1) }}\n{% endfor %}',
    '{% for row in nested recursive %}{% if row is iterable %}[{{ loop(row) }}]{{ loop.depth }}{% else %}{{ row }}{% endif %}{% endfor %}', '{% set x = 1 %}{% for i in items %}{% set x = i %}{% endfor %}{{ x }}',
    '{% set ns = namespace(t=0) %}{% for i in items %}{% set ns.t = ns.t + i %}{% endfor %}{{ ns.t }}', '{% set a, b = 1, 2 %}{{ a }}{{ b }}', '{% set x %}a{{ n }}b{% endset %}{{ x|upper }}', '{% set x | upper %}abc{% endset %}{{ x }}',
    '{% macro m(a, b=2, *args, **kw) %}{{ a }}-{{ b }}-{{ args }}-{{ kw }}{% endmacro %}{{ m(1) }} {{ m(1, 3, 4, z=5) }} {{ m.name }} {{ m.arguments }}', '{% macro m(a) %}{{ varargs }}{{ kwargs }}{% endmacro %}{{ m(1, 2, x=3) }}', '{% macro m(a) %}{{ a }}{% endmacro %}{{ m(1, 2) }}', '{% macro m(a) %}[{{ a }}]{% endmacro %}{{ m() }}',
    '{% macro box(t) %}<{{ t }}>{{ caller(5) }}</{{ t }}>{% endmacro %}{% call(x) box("p") %}in {{ x }}{% endcall %}', '{% filter upper %}abc {{ name }}{% endfilter %}', '{% raw %}{{ x }} {% if %}{% endraw %}', '{# gone #}a{#- b -#} c', '{% with a = 1, b = 2 %}{{ a + b }}{% endwith %}{{ a }}',
    'a\n{%- if yes %}\n b\n{%- endif %}\nc\n', 'x  {{- 1 -}}  y', '{% if n > 5 and name == "sw-1" %}A{% elif n %}B{% else %}C{% endif %}', '{% if nothing %}a{% else %}b{% endif %}', '{{ nothing }}|{{ nothing.x }}', '{% block a %}x{% endblock %}{{ self.a() }}',
    'hostname {{ name }}\n!\n{% for i in interfaces %}\ninterface {{ i.name }}\n{% if i.desc %}\n description {{ i.desc }}\n{% endif %}\n{% for ip in i.ips %}\n ip address {{ ip.split("/")[0] }} {{ ip.split("/")[1]|int }}{{ " secondary" if not loop.first }}\n{% endfor %}\n{{ " no" if i.enabled }} shutdown\n{% endfor %}\n',
    '{% for site, group in vlans|groupby("site") %}{{ site }}: {% for v in group %}{{ v.vid }} {% endfor %}\n{% endfor %}', '{% do items.append(1) %}', '{{', '{% if %}', '{% for %}', '{% endfor %}', '{% if x %}', '{{ a b }}', '{% zz %}', '{{ "a }}', '{{ 1 + }}', '{% include "x" %}', '{% for i in 5 %}{% endfor %}', '{{ foo() }}', '{{ name() }}', '{{ name.zz() }}',
    '{%+ if yes %}a{% endif +%}\n b', '  {% if yes %}\n  a\n  {% endif %}\n  b', '{{ {"a": {"b": 1}}.a.b }}', '{{ "a" "b" }}', "{{ 'it''s' }}", '{{ "\\n\\t\\x41\\u00e9" }}', '{{ [1, 2, 3,] }}', '{{ (1 if yes else 2) + 3 }}', '{{ yes is true and no is false }}', '{{ not 1 == 2 }}', '{{ -items[0]|abs }}', '{{ 2 + 3|string|length }}', '{{ n if n < 5 }}x', '{{ items|map("string")|join("-")|replace("-", "+") }}', '{% set items = [1] %}{{ items }}',
    '{% for a, b in [(1, 2), (3, 4)] %}{{ a * b }} {% endfor %}', '{% for i in items|sort %}{% for j in range(i) %}{{ loop.index }}{{ "," }}{% endfor %};{% endfor %}', '{% import "x" as y %}', '{{ loop }}', '{{ range }}', '{{ d }}{{ items }}{{ mixed }}', '{{ [1.0, 1e100, 1e-7, 123456789012345678.0, 0.0001] }}', '{{ ["it\'s", \'q"\', "both\'\\"", "ü\\n"] }}',
]
cases = []
def add(source, **options):
    env = SandboxedEnvironment(**options)
    env.filters.pop('env', None)
    try:
        out = {'want': env.from_string(source).render(json.loads(json.dumps(CONTEXT)))}
    except Exception as e:
        out = {'error': type(e).__name__, 'message': str(e)}
    # Left out on purpose: byte strings, which templates here cannot have; loaders, which always exist here; and places in memory.
    if source not in ('{{ name.encode(\'utf-8\') }}', '{% include "x" %}', '{% import "x" as y %}') and ' at 0x' not in json.dumps(out):
        cases.append({'source': source, **({'options': options} if options else {}), **out})
lines = [l for l in EXPR.strip().split('\n')]
for l in lines:
    depth, part, quote = 0, '', ''
    for c in l + '|':
        if quote: quote = '' if c == quote else quote
        elif c in '\'"': quote = c
        elif c in '([{': depth += 1
        elif c in ')]}': depth -= 1
        elif c == '|' and not depth: add('{{ ' + part + ' }}'); part = ''; continue
        part += c
for e in FILTER.strip().split(';;'): add('{{ ' + e + ' }}'); add('{{ ' + e + ' }}', autoescape=True) if 'html' in e or 'xmlattr' in e or 'urlize' in e else None
for s in WHOLE:
    add(s)
    if '\n' in s: add(s, trim_blocks=True, lstrip_blocks=True); add(s, trim_blocks=True, keep_trailing_newline=True)
    if 'html' in s or 'macro' in s or 'set x' in s: add(s, autoescape=True)
pathlib.Path(__file__).resolve().parent.parent.joinpath('tests/jinja_cases.json').write_text(json.dumps({'context': CONTEXT, 'cases': cases}, ensure_ascii=False, indent=0))
print(len(cases), 'cases')
