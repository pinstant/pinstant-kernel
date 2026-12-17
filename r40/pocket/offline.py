"""Generate explicit offline defaults for optional dashboard services."""
import re
from image import root
s=(root/'sdk/include/pinstant/pin_shell.h').read_text()
s=re.sub(r'/\*.*?\*/|//[^\n]*','',s,flags=re.S)
print('#include <string.h>\n#include <pinstant/pin_abi.h>\n#include <pinstant/pin_shell.h>')
for typ,name,args in re.findall(r'^([\w \t*]+?)\b(pin_shell_\w+)(\([^;]*?\));',s,re.M):
    if name.startswith('pin_shell_migration_'):continue
    typ=typ.strip()
    result='-1'
    if typ=='void':result=''
    elif typ=='struct pin_image':result='(struct pin_image){0}'
    elif '*' in typ:result='""' if 'char' in typ else 'NULL'
    elif typ!='int' or name.endswith(('_count','_state','_ready','_enabled','_active','_available','_online')):result='0'
    clear='if(out)memset(out,0,sizeof *out);' if re.search(r'struct \w+\s*\*out\b',args) else ''
    print(f'__attribute__((weak)) {typ} {name}{args}{{{clear}return {result};}}')
