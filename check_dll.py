# Run by build.bat. Fails the build if d3d9.dll could reach the network contains
# a path from the build machine, or has lost one of its memory protections.
import re, struct, sys
d = open(sys.argv[1], 'rb').read()
u16 = lambda o: struct.unpack_from('<H', d, o)[0]
u32 = lambda o: struct.unpack_from('<I', d, o)[0]
pe = u32(60); opt = pe + 24; sec = opt + u16(pe + 20)
sections = [(d[o:o+8].rstrip(b'\0').decode(), u32(o+12), u32(o+8), u32(o+20), u32(o+36))
            for o in range(sec, sec + 40 * u16(pe + 6), 40)]
def at(rva):
    return next(raw + rva - va for _, va, size, raw, _ in sections if va <= rva < va + size)
def text(o): return d[o:d.index(b'\0', o)].decode()

bad = []
dlls, o = [], at(u32(opt + 112 + 8))            # import directory
while u32(o + 12): dlls.append(text(at(u32(o + 12))).upper()); o += 20
if set(dlls) - {'KERNEL32.DLL', 'USER32.DLL'}: bad.append('unexpected imports: %s' % dlls)
if u32(opt + 112 + 13 * 8): bad.append('delay-loaded imports')
words = rb'ws2_32|wsock32|mswsock|winhttp|wininet|urlmon|dnsapi|iphlpapi|webio|httpapi|websocket|https?://|ftp://|WSAStartup|InternetOpen|URLDownload|getaddrinfo'
hits = set(re.findall(words, d, re.I)) | set(re.findall(words, d.replace(b'\0', b''), re.I))
if hits: bad.append('network names: %s' % hits)
for x in (d, d.replace(b'\0', b'')):              # the build machine's user name and folders
    for m in set(re.findall(rb'[A-Z]:\\Users\\[^\\]*|[\w\\]+\.pdb', x, re.I)): bad.append('build path: %s' % m)
for name, _, _, _, flags in sections:
    if flags & 0x20000000 and flags & 0x80000000: bad.append('section %s is writable and executable' % name)
for bit, what in ((0x20, 'high-entropy ASLR'), (0x40, 'ASLR'), (0x100, 'DEP'), (0x4000, 'Control Flow Guard')):
    if not u16(opt + 70) & bit: bad.append('no ' + what)
for b in bad: print('CHECK FAILED:', b)
if bad: sys.exit(1)
print('Checked: imports only %s, no network code, no build paths, no writable+executable memory, ASLR, DEP, CFG' % ' and '.join(dlls))
