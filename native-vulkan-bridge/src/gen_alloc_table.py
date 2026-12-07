#!/usr/bin/python3
# Writes alloc_table.h: Vulkan commands that take a VkAllocationCallbacks pointer and its argument index.
# usage: /usr/bin/python3 gen_alloc_table.py <vk.xml>   (needs a Python with expat)
import sys, xml.etree.ElementTree as ET
root = ET.parse(sys.argv[1]).getroot()
ok = lambda e: e.get('api') is None or 'vulkan' in e.get('api').split(',')
alias, rows = {}, {}
for c in root.find('commands'):
    if c.get('alias'): alias[c.get('name')] = c.get('alias'); continue
    if not ok(c): continue
    params = [x.find('name').text for x in c.findall('param') if ok(x)]
    if 'pAllocator' in params: rows[c.find('proto').find('name').text] = params.index('pAllocator')
for a, t in alias.items():
    if t in rows: rows[a] = rows[t]
with open('alloc_table.h', 'w') as f:
    f.write("/* Generated from vk.xml: commands that take a VkAllocationCallbacks pointer, and its argument index. */\n")
    f.write("static const struct { const char *name; int index; } allocator_args[] = {\n")
    for k in sorted(rows): f.write('    {"%s", %d},\n' % (k, rows[k]))
    f.write("};\n")
