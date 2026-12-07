import sys, xml.etree.ElementTree as ET
vcx, out = sys.argv[1], sys.argv[2]
ns = {'m': 'http://schemas.microsoft.com/developer/msbuild/2003'}
r = ET.parse(vcx).getroot()
opts = []
for g in r.findall('m:ItemDefinitionGroup', ns):
    if 'Debug|x64' not in g.get('Condition', ''):
        continue
    cl = g.find('m:ClCompile', ns)
    inc = (cl.findtext('m:AdditionalIncludeDirectories', '', ns) or '')
    for d in inc.split(';'):
        d = d.strip()
        if d and not d.startswith('%('):
            opts.append(f'/I"{d}"')
    defs = (cl.findtext('m:PreprocessorDefinitions', '', ns) or '')
    for d in defs.split(';'):
        d = d.strip()
        if d and not d.startswith('%('):
            opts.append(f'/D{d}')
    add = (cl.findtext('m:AdditionalOptions', '', ns) or '')
    add = add.replace('%(AdditionalOptions)', '').replace('/external:I "', '/I"')
    opts.append(add.strip())
    pch = cl.findtext('m:PrecompiledHeaderFile', '', ns) or ''
    if pch:
        opts.append(f'/FI"{pch}"')
    break
opts += ['/std:c++20', '/EHsc', '/MTd', '/permissive-', '/Zs', '/nologo', '/MP', '/W1', '/D_DEBUG']
open(out, 'w', encoding='utf-8').write('\n'.join(opts) + '\n')
print('rsp written', len(opts))
