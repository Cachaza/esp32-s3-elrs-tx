"""Generate the OTA UID suffix using the pinned ELRS binary configurator rules."""
import getpass
import hashlib
import re
import sys


def suffix(phrase):
    if not phrase:
        raise ValueError('empty binding phrase')
    items = phrase.split(',')
    if 4 <= len(items) <= 6 and all(item.isdigit() and int(item) < 256 for item in items):
        uid = bytes(map(int,items))
    else:
        flag = f'-DMY_BINDING_PHRASE="{phrase}"'
        uid = hashlib.md5(flag.encode()).digest()[:6]
    return uid[-4:].hex()


if __name__ == '__main__':
    value = sys.argv[1]
    if value == '--phrase':
        value = suffix(getpass.getpass('Binding phrase (hidden): '))
    if not re.fullmatch('[0-9a-f]{8}',value) or value=='00000000':
        sys.exit('Use a nonzero eight-digit lowercase UID suffix or --phrase')
    print(value)
